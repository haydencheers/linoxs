#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Several services with Docker's own Compose in an environment (plan D.4),
# the way for Compose files that build images: tools/m6/compose-dind, a
# file with build:. (examples/compose is the same application for
# linoxs compose; tools/compose/example-test.sh.) Needs the network.
# Prints PASS/FAIL per check, then PASS or FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
B=build/host/linoxs; E=t-$$-compose; p=$((46000 + $$ % 3000)); fails=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-compose.XXXXXX")
check() {
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
up() {	# in the background, as from a terminal's one command
	"$B" env run $E /app/up </dev/null >"$tmp/log" 2>&1 & run=$!
	for _ in $(seq 1200); do
		curl -sf -m 5 http://127.0.0.1:$p/ && return
		kill -0 $run 2>/dev/null || { tail -20 "$tmp/log"; return; }
		sleep 0.2
	done
	echo "no answer"; tail -20 "$tmp/log"
}
trap '"$B" env stop $E >/dev/null 2>&1; "$B" env rm $E >/dev/null 2>&1; rm -r "$tmp"' EXIT
"$B" environment new $E docker:dind -m 4G -p $p:8080 -v "$root/tools/m6/compose-dind:/app:ro" 2>/dev/null
t=$SECONDS
check "one command: images pulled, one built, three services up" "$(up)" "visits: 1 in the database, 1 in the cache"
echo "      in $((SECONDS - t)) s"
run=$(pgrep -f "linoxs env run $E /app/up" | head -1)
check "they reach each other, again" "$(curl -s -m 10 http://127.0.0.1:$p/)" "visits: 2 in the database, 2 in the cache"
kill -INT "$run"
for _ in $(seq 300); do kill -0 "$run" 2>/dev/null || break; sleep 0.1; done
check "Ctrl-C stops them in order" "$(kill -0 "$run" 2>/dev/null && echo still running; grep -c 'Container app-.* Stopped' "$tmp/log")" 3
for _ in $(seq 100); do "$B" ls | grep -q "$E.*stopped" && break; sleep 0.1; done
check "and the environment" "$("$B" ls | grep -c "$E.*stopped")" 1
t=$SECONDS
check "up again: the data is still there" "$(up | cut -d, -f1)" "visits: 3 in the database"
echo "      in $((SECONDS - t)) s"
vm=$(lsof -nP -tiTCP:$p -sTCP:LISTEN | head -1); kill -9 "$vm"; sleep 1
check "and after the VM is killed" "$(up | cut -d, -f1)" "visits: 4 in the database"
[ $fails = 0 ] || sed "s/^/      /" "$tmp/log" | tail -30
[ $fails = 0 ] && echo PASS || { echo FAIL; exit 1; }

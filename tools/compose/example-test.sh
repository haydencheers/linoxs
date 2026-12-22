#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# examples/compose with linoxs compose: a web application, PostgreSQL and
# Redis, no Docker. Needs the network (Docker Hub, PyPI).
# Prints PASS/FAIL per check, then PASS or FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root/examples/compose" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
export PORT=$((47000 + $$ % 2000))
B="$root/build/host/linoxs"; P=lxex$$; fails=0
check() {
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
get() {
	for _ in $(seq 600); do
		curl -sf -m 5 http://127.0.0.1:$PORT/ && return
		sleep 0.3
	done
	echo "no answer"
}
trap '"$B" compose -p $P down -v >/dev/null 2>&1' EXIT
t=$SECONDS
"$B" compose -p $P up -d >/dev/null 2>&1
check "up -d: three services, by name" "$(get)" "visits: 1 in the database, 1 in the cache"
echo "      in $((SECONDS - t)) s"
check "db is healthy" "$("$B" compose -p $P ps | awk '$1 == "db" {print $2, $3}')" "running (healthy)"
downs() { "$B" compose -p $P logs db 2>/dev/null | grep -c 'database system is shut down'; }
before=$(downs)	# its first start shuts down once after setting up
"$B" compose -p $P stop >/dev/null 2>&1
check "stop: the database ended cleanly" "$(downs)" $((before + 1))
t=$SECONDS
"$B" compose -p $P up -d >/dev/null 2>&1
check "up again: the database kept its data" "$(get | cut -d, -f1)" "visits: 2 in the database"
echo "      in $((SECONDS - t)) s"
[ $fails = 0 ] && echo PASS || { "$B" compose -p $P logs 2>&1 | tail -30; echo FAIL; exit 1; }

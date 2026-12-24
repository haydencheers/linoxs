#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# What runs inside an environment, and its memory: linoxs ps --in NAME, and
# the Mac app's section of it (as text, --inside). A Compose project's
# services, an environment's programs, a container's. Port 49300. About 10
# seconds. PASS/FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
t=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-in.XXXXXX")
bad=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; bad=1; fi; }
L() { "$root/tools/lib/timeout.pl" 120 "$root/build/host/linoxs" "$@" </dev/null; }
# sizes as SIZE
app() { tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --inside "$1" | sed 's/[0-9.]* [kKM]*B$/SIZE/; s/[0-9.]* bytes$/SIZE/'; }
mem() { L ps --in "$1" --format json | python3 -I -c 'import json,sys
print(next((c["Memory"] or 0 for c in json.load(sys.stdin)["Items"] if c["Names"] == sys.argv[1]), 0))' "$2"; }
within() { python3 -I -c 'import sys; a, lo, hi = map(float, sys.argv[1:]); print(lo < a < hi or a)' "$@"; }
p=intest$$; m=compose-$p; e=inenv$$; c=incon$$

cat > "$t/compose.yaml" <<'YAML'
services:
  web:
    image: alpine:3.21
    command: sleep 600
    ports: ["49300:80"]
    healthcheck: {test: ["CMD", "true"], interval: 200ms}
  big:
    image: alpine:3.21
    command: sh /big.sh
    volumes: ["./big.sh:/big.sh:ro"]
  once:
    image: alpine:3.21
    command: sh -c "exit 3"
YAML
# 20 MB, held by a child of the service's program (the shell needs up to
# three times that while it reads them)
cat > "$t/big.sh" <<'SH'
[ -n "${1:-}" ] || { sh /big.sh child & wait; exit; }
x=$(head -c 20000000 /dev/zero | tr '\0' x)
sleep 600
SH
(cd "$t" && L compose -p $p up -d >"$t/up" 2>&1) &
(
	L environment new $e alpine:3.21; L env start $e
	L env cp "$t/big.sh" $e:/big.sh
	L env exec -d $e sh /big.sh child
	L env exec -d $e sleep 601; L env exec -d $e sleep 601
	L env exec -d $e tail -f /dev/null
) >"$t/env" 2>&1 &
L run -d --name $c alpine:3.21 sleep 602 >"$t/con" 2>&1 &
wait
i=0; until L ps --in $m | grep -q healthy && L ps -a --in $m | grep -q exited &&
	[ "$(mem $m big)" -gt 20000000 ] && [ "$(mem $e sh)" -gt 20000000 ] || [ $i = 50 ]; do sleep 0.2; i=$((i + 1)); done

check "compose: what runs" "$(L ps --in $m --format '{{.Names}} {{.Image}} {{.State}} {{.Ports}}' | head -1)" "web alpine:3.21 running 49300->80/tcp"
check "compose: without -a, not what has ended" "$(L ps -q --in $m | xargs)" "web big"
check "compose: health and exit status" "$(L ps -a --in $m --format '{{.Names}} {{.Status}}' | xargs)" "web running (healthy) big running once exited (3)"
check "compose: in the app" "$(app $m)" "# Compose services: 2 of 3 running, SIZE
web | alpine:3.21 | running (healthy) | 49300 → 80 | SIZE
big | alpine:3.21 | running |  | SIZE
once | alpine:3.21 | exited (3) |  | -"
check "compose: a service's memory, with its children's" "$(within "$(mem $m big)" 2e7 8e7)" True
check "compose: a small one's is its own only" "$(within "$(mem $m web)" 1e5 3e6)" True

check "programs: the largest first, those of one name together" \
	"$(L ps --in $e --format '{{.Names}} {{.Processes}}' | sort -k2 -n | xargs) $(L ps -q --in $e | head -1)" "sh 1 tail 1 sleep 3 sh"
check "programs: memory" "$(within "$(mem $e sh)" 2e7 8e7)" True
check "programs: in the app" "$(app $e | sort)" "# Programs: SIZE
sh | sh /big.sh child | running |  | SIZE
sleep | 3 processes | running |  | SIZE
tail | tail -f /dev/null | running |  | SIZE"
check "a container: its program" "$(L ps --in $c --format '{{.Names}} {{.Command}}')" "sleep sleep 602"
L exec $c rm /bin/busybox
check "it needs no shell or tools there" "$(L ps -q --in $c)" sleep
L env stop $e >/dev/null 2>&1
check "one that is stopped is not started" "$(L ps --in $e 2>&1; L ls | awk -v n=$e '$1==n{print $3}')" "linoxs: $e is not running
stopped"
[ $bad = 0 ] || tail -5 "$t/up" "$t/env" "$t/con"
(cd "$t" && L compose -p $p down -v) >/dev/null 2>&1 &
L env rm $e >/dev/null 2>&1 &
L rm -f $c >/dev/null 2>&1 &
wait
rm -rf "$t"
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }

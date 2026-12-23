#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# The containers inside an environment: linoxs ps --in NAME, and the Mac app's
# section of them (as text, --containers). A Compose project's services, a
# real dockerd's containers (docker:dind; no image is pulled inside), and an
# environment with neither. Port 49300. About 20 seconds. PASS/FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
t=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-in.XXXXXX")
bad=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; bad=1; fi; }
L() { "$root/tools/lib/timeout.pl" 120 "$root/build/host/linoxs" "$@" </dev/null; }
app() { tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --containers "$1"; }
p=intest$$; m=compose-$p; d=indock$$; n=inplain$$

cat > "$t/compose.yaml" <<'YAML'
services:
  web:
    image: alpine:3.21
    command: sleep 600
    ports: ["49300:80"]
    healthcheck: {test: ["CMD", "true"], interval: 200ms}
  once:
    image: alpine:3.21
    command: sh -c "exit 3"
YAML
(cd "$t" && L compose -p $p up -d >"$t/up" 2>&1) &
(
	L create $d --image docker:dind >/dev/null 2>&1; L start $d >/dev/null 2>&1
	L exec $d sh -c 'mkdir -p /var/lib/docker; mount -t tmpfs none /var/lib/docker'
	L exec -d $d sh -c 'exec dockerd >/tmp/d.log 2>&1'
	L exec $d sh -c 'i=0; until docker info >/dev/null 2>&1 || [ $i = 200 ]; do sleep 0.2; i=$((i + 1)); done
		tar c -C / bin lib | docker import - tiny:1
		docker run -d --name web -p 8080:80 tiny:1 /bin/sleep 600
		docker run --name done tiny:1 /bin/true
		docker run -d --name still tiny:1 /bin/sleep 600; docker pause still'
) >"$t/dock" 2>&1 &
(L create $n --image alpine:3.21; L start $n) >/dev/null 2>&1 &
wait
i=0; until L ps --in $m | grep -q healthy && L ps -a --in $m | grep -q exited || [ $i = 50 ]; do sleep 0.2; i=$((i + 1)); done

f='{{.Names}} {{.Image}} {{.State}} {{.Ports}} {{.Runtime}}'
check "compose: what runs" "$(L ps --in $m --format "$f")" "web alpine:3.21 running 49300->80/tcp compose"
check "compose: -a, all; -q, names" "$(L ps -a -q --in $m | xargs)" "web once"
check "compose: health and exit status" "$(L ps -a --in $m --format '{{.Status}}' | xargs)" "running (healthy) exited (3)"
check "compose: in the app" "$(app $m)" "# Compose services: 1 of 2 running
web | alpine:3.21 | running | 49300 → 80
once | alpine:3.21 | exited | "
check "docker: what runs, and what is paused" "$(L ps --in $d --format '{{.Names}} {{.Image}} {{.State}} {{.Runtime}}')" "still tiny:1 paused docker
web tiny:1 running docker"
check "docker: in the app, one line for a port" "$(app $d)" "# Containers (Docker): 1 of 3 running
web | tiny:1 | running | 8080 → 80
still | tiny:1 | paused | 
done | tiny:1 | exited | "
check "neither: none, and it says so" "$(L ps -q --in $n 2>&1)" \
	"linoxs: neither Docker nor Podman runs in $n, and it is not a Compose project's machine"
check "neither: nothing in the app" "$(app $n)" ""
# dockerd that hangs: an error, not a list that is empty
L exec $d sh -c 'kill -STOP $(cat /var/run/docker.pid)'
check "docker hangs: says so" "$(L ps --in $d 2>&1)" "linoxs: docker in $d did not answer"
L exec $d sh -c 'kill -CONT $(cat /var/run/docker.pid)'
L stop $n >/dev/null 2>&1
check "one that is stopped is not started" "$(L ps --in $n 2>&1; L ls | awk -v n=$n '$1==n{print $3}')" "linoxs: $n is not running
stopped"
[ $bad = 0 ] || tail -5 "$t/up" "$t/dock"
(cd "$t" && L compose -p $p down -v) >/dev/null 2>&1 &
L rm -f $d >/dev/null 2>&1 &
L rm $n >/dev/null 2>&1 &
wait
rm -rf "$t"
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }

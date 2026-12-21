#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M6 test: container images (decision 0007), without a network or any
# container tool.
#
#   tools/m6/exit-test.sh
#
# A hand-made image (make-test-image.py) goes through a small registry
# (registry.py) and through `linoxs load`. Checks: token login, redirects,
# digests, the cache, layer rules, the image's config, and what a container
# should and should not see. Prints PASS/FAIL per check, then PASS or FAIL;
# exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
B=build/m4/bin
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-m6.XXXXXX")
reg=
trap '[ -n "$reg" ] && kill $reg 2>/dev/null; rm -rf "$tmp"' EXIT
export LINOXS_HOME="$tmp/store"
fails=0

make -s -C host >/dev/null || exit 1
[ -f build/guest/initramfs.cpio ] || tools/guest/build.sh >/dev/null
[ -x build/guest/unpack-root/usr/bin/linoxs-unpack ] || tools/guest/build-unpack.sh >/dev/null
[ -x $B/busybox ] || tools/m4/build-tests.sh >/dev/null

L() { tools/lib/timeout.pl 120 build/host/linoxs "$@" </dev/null; }
check() {	# check NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}

python3 -I tools/m6/make-test-image.py $B/busybox "$tmp/layout" || exit 1
python3 -I tools/m6/registry.py "$tmp/layout" "$tmp/port" >"$tmp/reg.log" 2>&1 & reg=$!
for i in 1 2 3 4 5 6 7 8 9 10; do [ -s "$tmp/port" ] && break; sleep 0.3; done
R=localhost:$(cat "$tmp/port")

got=$(L run --no-net --image $R/test/app:1 2>"$tmp/err" | tr '\n' ';')
check "pull and run: environment, user, workdir, entrypoint, command" "$got" "a b /srv;/srv;77;default cmd;"
check "the token is not sent to the redirect's host" "$(cat "$tmp/reg.log")" ""

L run --no-net --image $R/test/bad:1 true >"$tmp/out" 2>&1; st=$?
# "bad" serves a corrupt layer, which we must not even ask for again
check "shared layers come from the cache" "$st" 0
L images >"$tmp/out"; check "images lists both" "$(wc -l <"$tmp/out" | tr -d ' ')" 2

(export LINOXS_HOME="$tmp/store-bad"; L run --no-net --image $R/test/bad:1 >"$tmp/out" 2>&1); st=$?
check "a corrupted layer is refused" "$st $(grep -c 'does not match its digest' "$tmp/out")" "125 1"

kill $reg; wait $reg 2>/dev/null; reg=
check "runs from the store with the registry gone" "$(L run --no-net --image $R/test/app:1 hi 2>&1 | tail -1)" "hi"

# On a terminal: the unpacking VM must not be suspended for touching it.
LINOXS_HOME="$tmp/store-tty" python3 -I tools/lib/on-tty.py 60 build/host/linoxs load "$tmp/layout" tty:1 >"$tmp/out" 2>&1
check "unpacking an image on a terminal" "$?" 0

L load "$tmp/layout" test:1 2>/dev/null
in_image() { L run --no-net --image test:1 --entrypoint '' -u 0 sh -c "$1" 2>&1; }
got=$(in_image 'cd /; busybox find opq file2dir dir2file keep srv escape1 escape2 Case case | busybox sort' | tr '\n' ' ')
check "layer rules: whiteouts, opaque, replacement, names that climb out" "$got" \
	"Case case dir2file escape1 escape2 file2dir file2dir/in keep keep/high keep/low opq opq/new opq/sub opq/sub/new srv srv/escape3 "
got=$(in_image 'cd /; busybox ls -d gone gonedir 2>/dev/null; busybox stat -c "%n %a %u:%g %h %Y" owned hard keep /' | tr '\n' ';')
check "mode, owner, links, times" "${got% *}" "owned 4750 77:78 1 1000000000;hard 644 0:0 2 1000000000;keep 711 0:0 2 1000000000;/ 755 0:0 1"
got=$(in_image "busybox ls $root 2>/dev/null | busybox wc -l")
check "the Mac's files are not visible" "$(echo $got)" "0"
in_image 'echo changed >/keep/low; busybox rm /Case' >/dev/null
check "the image is not changed by a run" "$(in_image 'busybox cat /keep/low /Case')" "lowupper"

got=$(L run --no-net --image test:1 --entrypoint '' sh -c 'exec -a busybox /capped grep CapEff /proc/self/status' 2>&1)
check "file capabilities (CAP_NET_RAW for user app)" "$(echo $got)" "CapEff: 0000000000002000"
L run -d --rm --no-net --name sick --health-retries 7 --entrypoint busybox test:1 sleep 60 >/dev/null 2>&1
for _ in $(seq 100); do [ "$(L ps -q -f health=healthy)" ] && break; sleep 0.05; done
check "the image's own health check, as its user" "$(L inspect -f '{{.State.Health.Status}} {{(index .State.Health.Log 0).Output}} {{.Config.Healthcheck.Retries}}' sick | xargs)" "healthy 77 7"
L stop -t 1 sick >/dev/null
L rmi test:1 2>/dev/null
got="$(L images | wc -l | tr -d ' ') $(L run --no-net --image $R/test/app:1 kept 2>&1 | tail -1)"
L tag $R/test/app:1 other:2; L tag nosuch:1 x 2>/dev/null; st=$?
check "tag: another name" "$st $(L run --no-net --image other:2 kept 2>&1 | tail -1)" "125 kept"
L tag other:2 other:3; id=$(L images -q other:2)
check "rmi by ID: not one of several names" "$(L rmi $id 2>&1; echo $?) $(L images -q | grep -c "$id")" "linoxs: $id has 4 names; -f removes them all
1 4"
check "rmi: what is there goes, what is not is said" "$(L rmi other:3 nosuch:1 2>&1 | sort | xargs) $(L images -q | grep -c "$id")" "linoxs: no such image: nosuch:1 linoxs: removed other:3 3"
L create --name uses --no-net other:2 >/dev/null 2>&1
check "system df" "$(L system df | awk '/^Images|^Containers/ {print $1, $2, $3}' | xargs)" "Images 1 1 Containers 1 0"
L image prune -a -f >"$tmp/out" 2>&1
check "image prune -a leaves what a container is made of" "$(L images | wc -l | tr -d ' ')" "3"
check "prune asks first" "$(echo n | L system prune -a | grep -c 'Are you sure') $(L ps -aq | wc -l | tr -d ' ')" "1 1"
L system prune -a -f >"$tmp/out" 2>&1
check "system prune -a: containers, then images" "$(L ps -aq | wc -l | tr -d ' ') $(L images | wc -l | tr -d ' ') $(grep -c 'reclaimed space: [1-9]' "$tmp/out")" "0 0 1"
L rmi $R/test/app:1 $R/test/bad:1 2>/dev/null
check "rmi keeps what other names use, then frees everything" "$got $(find "$LINOXS_HOME/blobs" "$LINOXS_HOME/images" -type f | wc -l | tr -d ' ')" "2 kept 0"

if [ $fails = 0 ]; then echo PASS; else echo "FAIL ($fails)"; exit 1; fi

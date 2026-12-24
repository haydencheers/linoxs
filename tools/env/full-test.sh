#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# An environment on a full disk: the Mac's, then its own (plan D.5).
#
#   tools/env/full-test.sh
#
# Uses a 900 MB disk image of its own, not the Mac's disk. LINOXS: the CLI
# to test (default build/host/linoxs). LINOXS_HOME needs debian:13 (default
# build/m6/store2). Prints PASS/FAIL per check, then PASS or FAIL; exit
# status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
S=${LINOXS_HOME:-$root/build/m6/store2}; X=${LINOXS:-$root/build/host/linoxs}; fails=0
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-full.XXXXXX")" && pwd -P); V=$tmp/v; mkdir "$V"
L() { tools/lib/timeout.pl 60 "$X" "$@" </dev/null 2>&1; }
end() {
	L env stop f >/dev/null
	for i in 1 2 3 4 5 6 7 8 9 10; do hdiutil detach -quiet "$V" 2>/dev/null && break; sleep 1; done
	mount | grep -q " $V " || rm -r "$tmp"
}
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
has() { # NAME GOT PART
	case $2 in *"$3"*) echo "PASS  $1";; *) echo "FAIL  $1"; echo "  got:  $2"; echo "  want: ...$3..."; fails=$((fails + 1));; esac
}
hdiutil create -quiet -size 900m -fs APFS -volname linoxs-full "$tmp/d.dmg" &&
	hdiutil attach -quiet -nobrowse -mountpoint "$V" "$tmp/d.dmg" || { echo "FAIL (no disk image)"; exit 1; }
trap end EXIT
ref=refs/docker.io%2Flibrary%2Fdebian:13; id=$(head -1 "$S/$ref" | cut -c8-)
export LINOXS_HOME=$V/h; mkdir -p "$V/h/refs" "$V/h/images/$id" "$V/h/blobs/sha256"
cp "$S/$ref" "$V/h/refs"; cp "$S/blobs/sha256/$id" "$V/h/blobs/sha256"
for f in "$S/images/$id"/*; do case $f in *.ext4) ;; *) cp "$f" "$V/h/images/$id";; esac; done
python3 -I - "$S/images/$id/rootfs.ext4" "$V/h/images/$id/rootfs.ext4" <<'PY'
import os, sys		# cp would write the holes too
a = os.open(sys.argv[1], os.O_RDONLY); b = os.open(sys.argv[2], os.O_WRONLY | os.O_CREAT, 0o644)
n = os.fstat(a).st_size; os.ftruncate(b, n); at = 0
while at < n:
    try: s = os.lseek(a, at, os.SEEK_DATA)
    except OSError: break
    at = os.lseek(a, s, os.SEEK_HOLE)
    while s < at: s += os.pwrite(b, os.pread(a, min(1 << 20, at - s), s), s)
PY
L environment new f debian:13 >"$tmp/out"; check "create" "$?" 0
out=$(L env run f sh -c 'head -c 50000000 /dev/urandom >/keep; sha256sum /keep >/sum; sync
	fallocate -l 20G /big 2>&1; while fallocate -l 100M /f$((i=i+1)) 2>/dev/null; do :; done
	dd if=/dev/zero of=/more bs=1M count=200 2>&1 | grep -o "No space.*"; rm /big /f* /more; echo x >/y && cat /y' | sort | uniq -c | awk '{$1=""; print}' | xargs)
check "its own disk full: an error, and it goes on" "$out" "No space left on device fallocate: fallocate failed: No space left on device x"
out=$(L env run f sha256sum -c /sum); check "no warning while there is room" "$out" "/keep: OK"
L env stop f >/dev/null; L backup f "$V/b.gz" >"$tmp/out"; check "backup" "$?" 0

out=$(L env run f sh -c 'dd if=/dev/urandom of=/fill bs=1M count=1500 conv=fsync; sha256sum -c /sum')
has "the Mac's disk full: the program gets an error" "$out" "No space left on device"
has "what was saved is right" "$out" "/keep: OK"
has "and we say why" "$out" "the Mac's disk is full"
L env stop f >/dev/null
no_room() { local o; o=$(L "${@:2}"); check "$1 fails" "$?" 125; has "$1 says why" "$o" "No space left on device"; }
no_room copy copy f g; no_room backup backup f "$V/c.gz"; no_room create environment new n debian:13; no_room restore restore "$V/b.gz" r
check "and they leave nothing" "$(ls -A "$V/h/envs") $(ls "$V" | xargs)" "f b.gz h"
has "reading still works" "$(L env run f sha256sum -c /sum)" "/keep: OK"
L env stop f >/dev/null

rm "$V/b.gz"; out=$(L env run f sh -c 'rm -f /fill; sync; sha256sum -c /sum; echo x >/y && sync && echo "wrote $(cat /y)"')
has "with room again it works" "$out" "wrote x"; has "with what was saved" "$out" "/keep: OK"
used=$(du -m "$V/h/envs/f/disk.ext4" | cut -f1)
check "the lost file's space is back on the Mac ($used MB)" "$((used < 400))" 1
L env stop f >/dev/null
L run --no-net --no-cwd --root "$(dirname "$X")/../guest/unpack-root" --disk "$V/h/envs/f/disk.ext4" e2fsck -fn /dev/ubda >"$tmp/out"
check "e2fsck finds nothing" "$?" 0
[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }

#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# smoke.sh ROOT IMAGE: run tools/m5/smoke-guest.sh in ROOT twice --
#   linoxs  : build/host/linoxs run --root ROOT (16 KiB pages)
#   ref     : chrooted into ROOT inside an Apple container VM from IMAGE
#             (an ordinary Linux kernel with 4 KiB pages)
# and print the two result columns side by side. Logs: build/m5/smoke/
# NAME/{linoxs,ref}/TEST.log.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
R=$1 image=$2
name=$(basename "$R")
out=$root/build/m5/smoke/$name
rm -rf "$out"; mkdir -p "$out/linoxs" "$out/ref"
cp "$root/tools/m5/smoke-guest.sh" "$out/guest.sh"

"$root/tools/lib/timeout.pl" 3600 "$root/build/host/linoxs" run -m 2G --no-cwd \
	--root "$R" -v "$out:/results" -e RES=/results/linoxs \
	sh /results/guest.sh </dev/null 2>&1 | tr -d '\r' >"$out/linoxs.txt"

container run --rm --cap-add ALL -m 4G -v "$R:/r" -v "$out:/results" "$image" sh -c '
	mkdir -p /r/dev /r/proc /r/sys /r/tmp &&
	mount -t proc proc /r/proc && mount -t sysfs sys /r/sys &&
	mount --rbind /dev /r/dev && mount -t tmpfs tmp /r/tmp &&
	mkdir -p /r/results && mount --bind /results /r/results &&
	mount --bind /etc/resolv.conf /r/etc/resolv.conf &&
	chroot /r sh -c "RES=/results/ref sh /results/guest.sh"' </dev/null >"$out/ref.txt" 2>"$out/ref.err"

echo "test            linoxs(16K)   ref(4K)"
grep -E '^(PASS|FAIL|SKIP) ' "$out/ref.txt" | while read -r r n s; do
	l=$(grep -E "^(PASS|FAIL|SKIP) $n( |\$)" "$out/linoxs.txt" | head -1)
	set -- $l
	printf '%-15s %-13s %s\n' "$n" "${1:-MISSING} ${3:-}" "$r ${s:-}"
done

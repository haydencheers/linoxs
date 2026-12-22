#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Builds the guest side of `linoxs run` in a Debian 13 container:
#   build/guest/initramfs.cpio  newc archive: /init (guest/init/linoxs-init.c,
#                               static), /dev/console
#   build/guest/linoxs-compose  static: services of a Compose project (decision 0021)
#   build/guest/initramfs-amd64.cpio  the same, then a second archive with
#                               QEMU's x86-64 user mode (QEMU 10.0, GPL-2.0,
#                               tools/guest/qemu.sh, built first when needed) as
#                               /qemu/x86_64-binfmt-P: for amd64 images
#                               (decision 0022), which alone carry its 5 MB
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out="${OUT:-$root/build/guest}"	# OUT: build elsewhere
mkdir -p "$out"
# The status is kept apart: through a pipe it would be lost (a stopped
# container service once left the old init in place with status 0)
q="$out/qemu/qemu-x86_64"
stale=$(find "$root/tools/guest" -name 'qemu*' -newer "$q" 2>/dev/null | head -1)
if [ ! -x "$q" ] || [ -n "$stale" ]; then
	OUT="$out" "$root/tools/guest/qemu.sh"
fi
st=0
container run --rm -v "$out:/out" -v "$root/guest:/guest:ro" -v "$root/kernel/overlay:/kernel/overlay:ro" debian:13 /bin/sh -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc libc6-dev cpio >/dev/null
T=/tree
mkdir -p $T/dev $T/proc $T/sys
gcc -static -O2 -Wall -Wextra -Wno-unused-result -o $T/init /guest/init/*.c
gcc -static -O2 -Wall -Wextra -Wno-unused-result -o /out/linoxs-compose /guest/compose/linoxs-compose.c
mknod -m 600 $T/dev/console c 5 1
cd $T && find . | sort | cpio -o -H newc --owner 0:0 --quiet > /out/initramfs.cpio
Q=/qemu-tree
mkdir -p $Q/qemu
cp /out/qemu/qemu-x86_64 $Q/qemu/x86_64-binfmt-P
cp /out/qemu/VERSION $Q/qemu/VERSION
cd $Q && find . | sort | cpio -o -H newc --owner 0:0 --quiet > /tmp/qemu.cpio
cat /out/initramfs.cpio /tmp/qemu.cpio > /out/initramfs-amd64.cpio
' >"$out/build.log" 2>&1 || st=$?
grep -v '^\[' "$out/build.log" || true
[ "$st" = 0 ] || { echo "guest build failed ($st): nothing new in $out" >&2; exit "$st"; }
ls -l "$out/initramfs.cpio" "$out/initramfs-amd64.cpio"

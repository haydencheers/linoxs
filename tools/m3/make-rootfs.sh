#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Builds build/m3/root.ext4: ext4 root with Debian's static BusyBox
# (busybox-static, aarch64) and the M3 test programs (tools/m3/tests/*.c,
# built static with gcc in the same container). /sbin/init is
# tools/m3/init.sh, which runs the tests and powers off.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out="$root/build/m3"
mkdir -p "$out"
container run --rm -v "$out:/out" -v "$root/tools/m3:/m3:ro" debian:13 /bin/sh -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends busybox-static e2fsprogs gcc libc6-dev >/dev/null
T=/tree
mkdir -p $T/bin $T/sbin $T/dev $T/proc $T/sys $T/tmp $T/etc $T/root $T/usr/bin $T/m3
cp /bin/busybox $T/bin/busybox
for a in $(/bin/busybox --list); do [ -e $T/bin/$a ] || ln -s busybox $T/bin/$a; done
mknod -m 600 $T/dev/console c 5 1
mknod -m 666 $T/dev/null c 1 3
cp /m3/init.sh $T/sbin/init
chmod 755 $T/sbin/init
for c in /m3/tests/*.c; do
	[ -e "$c" ] || continue
	n=$(basename "$c" .c)
	gcc -static -O2 -Wall -o $T/m3/$n "$c"
done
readelf -lW /bin/busybox | grep LOAD | head -3 > /out/busybox-segments.txt
rm -f /out/root.ext4
mkfs.ext4 -q -F -L linoxs-m3 -d $T /out/root.ext4 128M
'
ls -l "$out/root.ext4"
cat "$out/busybox-segments.txt"

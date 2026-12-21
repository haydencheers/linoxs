#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Builds build/guest/unpack-root/, the small Linux root in which
# linoxs-image runs guest/unpack/linoxs-unpack.c to turn image layers into
# an ext4 file: linoxs-unpack, Debian 13's e2fsprogs tools, and their
# libraries.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out="${OUT:-$root/build/guest}"	# OUT: build elsewhere
mkdir -p "$out"
rm -rf "$out/unpack-root"
container run --rm -v "$out:/out" -v "$root/guest:/guest:ro" debian:13 /bin/sh -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc libc6-dev libarchive-dev e2fsprogs >/dev/null
T=/out/unpack-root
mkdir -p $T/usr/bin $T/usr/sbin $T/lib $T/usr/share/doc
gcc -O2 -Wall -Wextra -Wno-unused-result -o $T/usr/bin/linoxs-unpack /guest/unpack/linoxs-unpack.c -larchive
for p in mke2fs tune2fs resize2fs e2fsck; do cp -L /usr/sbin/$p $T/usr/sbin/; done
for l in $(ldd $T/usr/bin/linoxs-unpack $T/usr/sbin/* | grep -o "/lib[^ ]*" | sort -u); do
	mkdir -p $T$(dirname $l); cp -L $l $T$l
	# keep the licence of every package we copy from
	p=$(dpkg -S "$(realpath $l)" | cut -d: -f1)
	mkdir -p $T/usr/share/doc/$p; cp -L /usr/share/doc/$p/copyright $T/usr/share/doc/$p/
done
mkdir -p $T/usr/share/doc/e2fsprogs; cp -L /usr/share/doc/e2fsprogs/copyright $T/usr/share/doc/e2fsprogs/
' 2>&1 | { grep -v '^\[' || true; }
du -sh "$out/unpack-root"

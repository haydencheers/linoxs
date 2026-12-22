#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# QEMU's x86-64 user mode for amd64 images (decision 0022), static, built in a
# Debian 13 container from Debian's QEMU 10.0 source with Debian's own patches
# (their -binfmt-P name is what guest/init registers) and ours,
# tools/guest/qemu-*.patch, for 16 KiB host pages (docs/upstream-bugs.md):
# madvise (Node), frag (libraries such as systemd's libaudit), and
# clone-ns (forks into new namespaces: systemd's services), recvmsg (a
# message without data: systemd's PrivateNetwork). Writes
# build/guest/qemu/qemu-x86_64 and VERSION. tools/guest/build.sh runs this
# when that file is missing or older than a patch; it takes some minutes.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out="${OUT:-$root/build/guest}/qemu"
mkdir -p "$out"
st=0
container run --rm -c "${CPUS:-8}" -m "${MEMORY:-8G}" -v "$out:/out" -v "$here:/in:ro" debian:13 /bin/sh -c '
set -e
export DEBIAN_FRONTEND=noninteractive
sed -i "s/^Types: deb$/Types: deb deb-src/" /etc/apt/sources.list.d/debian.sources
apt-get update -qq
apt-get install -y -qq --no-install-recommends dpkg-dev ca-certificates gcc g++ make ninja-build meson \
	pkg-config python3 python3-venv libglib2.0-dev libpcre2-dev libffi-dev zlib1g-dev >/dev/null
cd /tmp
apt-get source -qq --download-only qemu >/dev/null
dpkg-source -x --no-check qemu_*.dsc src >/dev/null	# with Debian'"'"'s patches applied
cd src
for p in /in/qemu-*.patch; do patch -p1 --quiet < "$p"; done
./configure --static --target-list=x86_64-linux-user --disable-system --disable-tools --disable-docs \
	--disable-werror --disable-capstone --disable-plugins --disable-install-blobs >/tmp/configure.log 2>&1 ||
	{ tail -30 /tmp/configure.log; tail -40 build/meson-logs/meson-log.txt 2>/dev/null; exit 1; }
ninja -C build qemu-x86_64 >/dev/null
strip build/qemu-x86_64
cp build/qemu-x86_64 /out/qemu-x86_64.new
mv /out/qemu-x86_64.new /out/qemu-x86_64
v=$(ls /tmp/qemu_*.dsc | sed "s/.*qemu_//; s/.dsc//")
echo "qemu $v (Debian 13 source, Debian patches) with tools/guest/$(cd /in && echo qemu-*.patch)" > /out/VERSION
' >"$out/build.log" 2>&1 || st=$?
grep -v '^\[' "$out/build.log" | tail -20 || true
[ "$st" = 0 ] || { echo "QEMU build failed ($st); log: $out/build.log" >&2; exit "$st"; }
ls -l "$out/qemu-x86_64"

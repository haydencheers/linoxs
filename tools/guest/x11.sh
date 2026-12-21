#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# What linoxs gui gives an environment for programs that know only X11 (plan
# G.8): build/guest/x11.tar, with xwayland-satellite (MPL-2.0) and what it needs
# to run in any distribution: a loader (as ld.so) and libraries. Built from
# Fedora's source package, which has all its Rust libraries in it, with
# xwayland-satellite.patch. PACKAGES names what it is made of, with licences.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out="${OUT:-$root/build/guest}"
mkdir -p "$out"
container run --rm -c 8 -m 4g -v "$out:/out" -v "$root/tools/guest:/in:ro" fedora:43 /bin/sh -euc '
dnf -q install -y --setopt=install_weak_deps=False cargo gcc clang-devel cpio patch xz libxcb-devel xcb-util-cursor-devel >/dev/null 2>&1
mkdir /b /t && cd /b
dnf -q download --source xwayland-satellite >/dev/null 2>&1
rpm2cpio *.src.rpm | cpio -idm --quiet
tar xf xwayland-satellite-*[0-9].tar.gz
cd xwayland-satellite-*/
tar xf ../xwayland-satellite-*-vendor.tar.xz
patch -p1 < /in/xwayland-satellite.patch
mkdir -p .cargo
printf "[source.crates-io]\nreplace-with = \"vendored-sources\"\n[source.vendored-sources]\ndirectory = \"vendor\"\n" > .cargo/config.toml
cargo build --release --offline --quiet --config profile.release.strip=true
p=$PWD/target/release/xwayland-satellite
files=$(ldd $p | grep -o "/[^ ]*\.so[^ ]*" | sort -u)
cp -L $p $files LICENSE /t/
mv /t/ld-linux-aarch64.so.1 /t/ld.so
{ echo "$(basename /b/*.src.rpm) MPL-2.0, with linoxs'\''s xwayland-satellite.patch; its Rust libraries:"
  cargo tree --offline --edges no-dev,no-build --prefix none --format "  {p} {l}" | sed "s/ (.*)//" | sort -u
  rpm -qf --qf "%{name}-%{version}-%{release} %{license}\n" $files | sort -u; } > /t/PACKAGES
cd /t && tar --format=ustar -cf /out/x11.tar.new * && mv /out/x11.tar.new /out/x11.tar
cat PACKAGES
'
ls -l "$out/x11.tar"

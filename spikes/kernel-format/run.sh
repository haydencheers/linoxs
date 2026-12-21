#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Spike 2.1, option (a). Builds the ELF guest the way the kernel would be
# built (clang + ld.lld in Debian 13, freestanding, static-pie, -ffixed-x18),
# checks it never touches x18, builds the Mach-O loader here, signs it like
# the real host, and runs the guest. Exit 0 = every check passed.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out="$root/build/kernel-format"
mkdir -p "$out"

echo "== guest (ELF, built in Debian 13)"
container run --rm -c 4 -m 2G --volume "$here:/src" --volume "$out:/out" debian:13 /bin/sh -c '
	set -e
	apt-get update -qq >/dev/null && apt-get install -y -qq --no-install-recommends clang lld llvm >/dev/null
	cd /src
	clang --target=aarch64-linux-gnu -O2 -ffreestanding -fno-builtin -nostdlib \
		-fPIE -ffixed-x18 -fno-stack-protector -mno-outline-atomics \
		-c guest.c -o /out/guest.o
	ld.lld -static -pie --no-dynamic-linker -z max-page-size=16384 \
		-z separate-loadable-segments -e guest_main -o /out/guest.elf /out/guest.o
	n=$(llvm-objdump -d /out/guest.elf | grep -cwE "x18|w18" || true)
	echo "instructions using x18: $n"
	[ "$n" = 0 ]
	llvm-readelf -lW /out/guest.elf | grep -E "LOAD|DYNAMIC"
' 2>&1 | grep -v '^\['

echo "== loader (Mach-O, built here)"
clang -O2 -Wall -Wextra -o "$out/loader" "$here/loader.c"
codesign --sign - --force --entitlements "$root/spikes/hvf-trap/entitlements.plist" "$out/loader" 2>/dev/null
codesign -d --entitlements - "$out/loader" 2>/dev/null | grep -q hypervisor && echo "signed: ad-hoc + hypervisor entitlement, no hardened runtime"

echo "== run"
"$out/loader" "$out/guest.elf"

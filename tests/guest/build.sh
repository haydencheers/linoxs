#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Build the static aarch64 Linux test programs into build/guest/.
#
# The task asked for clang --target=aarch64-linux-gnu -nostdlib -static
# -fuse-ld=lld, but this Mac has no ld.lld (Xcode ships no ELF linker and
# Apple's ld writes only Mach-O). Apple clang does emit aarch64 ELF objects,
# so we compile with it and link with tools/minild/minild.py, a small static
# linker for exactly this case. Set LD_LLD=/path/to/ld.lld to use lld instead.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root="$here/../.."
out="$root/build/guest"
mkdir -p "$out/obj"

CFLAGS="--target=aarch64-linux-gnu -O2 -ffreestanding -fno-builtin -nostdlib
 -fno-pic -fno-pie -fno-stack-protector -fno-common
 -fno-asynchronous-unwind-tables -fno-unwind-tables -Wall -Wextra -I$here/lib"

cc() { clang $CFLAGS -c "$1" -o "$2"; }
link() {
	o=$1; shift
	if [ -n "${LD_LLD:-}" ]; then
		"$LD_LLD" -static -e _start -o "$o" "$@"
	else
		python3 "$root/tools/minild/minild.py" -o "$o" "$@"
	fi
}

cc "$here/lib/crt.S" "$out/obj/crt.o"
cc "$here/lib/rt.c" "$out/obj/rt.o"
cc "$here/hello.S" "$out/obj/hello.o"
link "$out/hello" "$out/obj/hello.o"
cc "$here/regs.S" "$out/obj/regs.o"
link "$out/regs" "$out/obj/regs.o"
for p in demand tlb segv sysret kprobe bench; do
	cc "$here/$p.c" "$out/obj/$p.o"
	link "$out/$p" "$out/obj/crt.o" "$out/obj/$p.o" "$out/obj/rt.o"
done
echo "built: $(cd "$out" && ls -p | grep -v /)"

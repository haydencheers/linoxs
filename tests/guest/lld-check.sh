#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Cross-check the loader against a real ELF linker: link the same objects with
# ld.lld inside a Debian 13 container (Apple container), then run them.
# Needs: tests/guest/build.sh and spikes/hvf-trap/build.sh already run.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mkdir -p "$root/build/guest-lld"
container run --rm --volume "$root/build/guest:/g" --volume "$root/build/guest-lld:/o" \
	debian:13 sh -c '
	apt-get update -qq >/dev/null && apt-get install -y -qq lld >/dev/null 2>&1
	L=$(ls /usr/bin/ld.lld* | head -1); $L --version
	cd /g/obj
	$L -static -e _start -o /o/hello hello.o
	$L -static -e _start -o /o/regs regs.o
	for p in demand tlb segv sysret kprobe bench; do
		$L -static -e _start -o /o/$p crt.o $p.o rt.o
	done' </dev/null
B="$root/build/hvf-trap/hvf-trap"
fails=0
for p in hello regs demand tlb sysret segv kprobe bench; do
	want=0
	case $p in segv | kprobe) want=139 ;; esac
	"$B" "$root/build/guest-lld/$p" 1000 >/dev/null 2>&1 && got=0 || got=$?
	if [ "$got" = "$want" ]; then echo "PASS lld $p"; else echo "FAIL lld $p: $got"; fails=$((fails + 1)); fi
done
[ $fails = 0 ]

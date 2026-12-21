#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Control binaries for the 16K survey: tools/m4/tests/hello.c linked with
# 4 KiB maximum page size (as some toolchains and Android-style builds do),
# static and dynamic, with and without separate code segments. Debian 13
# container; output in build/m5/bin.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out=$root/build/m5/bin
mkdir -p "$out"
container run --rm -v "$out:/out" -v "$root/tools/m4/tests:/src:ro" debian:13 /bin/sh -c '
set -e
apt-get update -qq && apt-get install -y -qq --no-install-recommends gcc libc6-dev >/dev/null
for v in static dyn; do
	f=; [ $v = static ] && f=-static
	gcc $f -O2 -o /out/hello-4k-$v /src/hello.c -Wl,-z,max-page-size=4096 -Wl,-z,common-page-size=4096
	gcc $f -O2 -o /out/hello-4k-nosep-$v /src/hello.c -Wl,-z,max-page-size=4096 -Wl,-z,common-page-size=4096 -Wl,-z,noseparate-code
	# a shared library with 4 KiB alignment, used by a normal program
	gcc -O2 -fPIC -shared -o /out/lib4k.so -x c - -Wl,-z,max-page-size=4096 <<C
int lib4k(void) { return 42; }
C
done
gcc -O2 -o /out/uses-lib4k -x c - -L/out -l4k -Wl,-rpath,/opt/m5 <<C
#include <stdio.h>
int lib4k(void);
int main(void) { printf("lib4k says %d\n", lib4k()); return 0; }
C
'
ls "$out"

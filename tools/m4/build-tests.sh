#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Builds the M4 test programs into build/m4/bin (Linux arm64, static unless
# noted) in a Debian 13 container, plus Debian's static BusyBox.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out="$root/build/m4/bin"
mkdir -p "$out"
container run --rm -v "$out:/out" -v "$root/tools/m4/tests:/src:ro" debian:13 /bin/sh -c '
set -e
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends gcc libc6-dev busybox-static >/dev/null
for c in /src/*.c; do
	n=$(basename "$c" .c)
	gcc -static -O2 -Wall -o /out/$n "$c"
	gcc -O2 -Wall -o /out/$n-dyn "$c"
done
cp /bin/busybox /out/busybox
' 2>&1 | { grep -v '^\[' || true; }
ls "$out"

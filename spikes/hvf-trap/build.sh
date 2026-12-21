#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Build hvf-trap (ad-hoc signed with com.apple.security.hypervisor) and the
# guest test programs. Output: build/hvf-trap/hvf-trap, build/guest/*.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root="$here/../.."
out="$root/build/hvf-trap"
mkdir -p "$out"
clang -O2 -g -Wall -Wextra -std=c11 -D_DARWIN_C_SOURCE -framework Hypervisor \
	-I"$here/src" -o "$out/hvf-trap" "$here/src/main.c" "$here/src/s1pt.c" "$here/src/shim.S"
codesign --sign - --force --entitlements "$here/entitlements.plist" "$out/hvf-trap"
"$root/tests/guest/build.sh"

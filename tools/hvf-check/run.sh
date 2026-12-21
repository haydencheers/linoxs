#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Build hvf-check twice: ad-hoc signed with the hypervisor entitlement, and
# without it. Expect the first to PASS and the second to fail with HV_DENIED.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out="$here/../../build/hvf-check"
mkdir -p "$out"

clang -O2 -Wall -Wextra -framework Hypervisor -o "$out/hvf-check" "$here/hvf_check.c"
cp "$out/hvf-check" "$out/hvf-check-noent"
codesign --sign - --force --entitlements "$here/entitlements.plist" "$out/hvf-check"
codesign --sign - --force "$out/hvf-check-noent"

echo "== ad-hoc signed, with entitlement"
"$out/hvf-check" || true
echo
echo "== same, 4KB IPA granule"
"$out/hvf-check" --4k || true
echo
echo "== ad-hoc signed, no entitlement (expected to fail)"
"$out/hvf-check-noent" || true

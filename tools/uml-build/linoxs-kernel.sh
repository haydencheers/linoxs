#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Build the UML kernel for the linoxs macOS host (CONFIG_UML_HOST_LINOXS) in
# a Debian 13 container. Source: a case-sensitive checkout (default
# /Volumes/linoxs-cs/linux; KSRC=...). Objects: O=/work/build-linoxs[VARIANT] on the
# linoxs-uml container volume (VOLUME=...: another, for a second checkout). Result: build/uml-linoxs/linux.elf plus logs.
#
#   tools/uml-build/linoxs-kernel.sh            defconfig + fragments, build
#   TARGET=olddefconfig tools/uml-build/...     any make target instead
#   VARIANT=-4k tools/uml-build/...             a variant: also applies
#       tools/uml-build/linoxs-4k.config, builds in its own object dir,
#       and writes build/uml-linoxs-4k/
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
ksrc=${KSRC:-/Volumes/linoxs-cs/linux}
"$root/tools/source-disk.sh" "$ksrc"
variant=${VARIANT:-}
out="$root/build/uml-linoxs$variant"
mkdir -p "$out"
cp "$here/linoxs.config" "$here/linoxs-host.config" "$out/"
: > "$out/variant.config"
[ -z "$variant" ] || cp "$here/linoxs$variant.config" "$out/variant.config"

# New kernel files live in the linoxs repo (kernel/overlay, partly generated
# by tools/hostabi/gen.py); copy them over the checkout before every build.
rsync -a "$root/kernel/overlay/" "$ksrc/"

container run --rm -i -c "${CPUS:-8}" -m "${MEMORY:-12G}" \
	--volume "${VOLUME:-linoxs-uml}:/work" --volume "$ksrc:/src" --volume "$out:/out" \
	debian:13 /bin/sh -s <<INNER 2>&1 | grep -v '^\[' | tee "$out/run.log"
set -e
export DEBIAN_FRONTEND=noninteractive
command -v clang >/dev/null || { apt-get update -qq && apt-get install -y -qq --no-install-recommends clang lld llvm make bc flex bison libc6-dev perl python3 >/dev/null; }
M="make -C /src O=/work/build-linoxs$variant ARCH=um SUBARCH=arm64 LLVM=1"
mkdir -p /work/build-linoxs$variant
if [ "\${TARGET:-}" = "" ]; then
	\$M defconfig >/dev/null
	# Later lines win for a repeated symbol, so fragments override defconfig.
	cat /out/linoxs.config /out/linoxs-host.config /out/variant.config >>/work/build-linoxs$variant/.config
	\$M olddefconfig >/dev/null 2>&1
	grep -q '^CONFIG_UML_HOST_LINOXS=y' /work/build-linoxs$variant/.config || { echo "UML_HOST_LINOXS did not stick"; exit 1; }
	\$M -j\$(nproc) vmlinux >/out/build.log 2>&1 || { grep -E "error|undefined" /out/build.log | sort | uniq -c | sort -rn | head -60; echo "BUILD FAILED"; exit 1; }
	cp /work/build-linoxs$variant/vmlinux /out/linux.elf
	cp /work/build-linoxs$variant/.config /out/config
	echo "BUILD OK"
else
	\$M \$TARGET
fi
INNER

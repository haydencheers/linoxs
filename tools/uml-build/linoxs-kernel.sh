#!/bin/sh
# Build the UML kernel for the linoxs macOS host (CONFIG_UML_HOST_LINOXS) in
# a Debian 13 container. Source: a case-sensitive checkout (default
# /Volumes/linoxs-cs/linux; KSRC=...). Objects: O=/work/build-linoxs on the
# linoxs-uml container volume. Result: build/uml-linoxs/linux.elf plus logs.
#
#   tools/uml-build/linoxs-kernel.sh            defconfig + fragments, build
#   TARGET=olddefconfig tools/uml-build/...     any make target instead
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
ksrc=${KSRC:-/Volumes/linoxs-cs/linux}
out="$root/build/uml-linoxs"
mkdir -p "$out"
cp "$here/linoxs.config" "$here/linoxs-host.config" "$out/"

# New kernel files live in the linoxs repo (kernel/overlay, partly generated
# by tools/hostabi/gen.py); copy them over the checkout before every build.
rsync -a "$root/kernel/overlay/" "$ksrc/"

container run --rm -i -c "${CPUS:-8}" -m "${MEMORY:-12G}" \
	--volume linoxs-uml:/work --volume "$ksrc:/src" --volume "$out:/out" \
	debian:13 /bin/sh -s <<INNER 2>&1 | grep -v '^\[' | tee "$out/run.log"
set -e
export DEBIAN_FRONTEND=noninteractive
command -v clang >/dev/null || { apt-get update -qq && apt-get install -y -qq --no-install-recommends clang lld llvm make bc flex bison libc6-dev perl python3 >/dev/null; }
M="make -C /src O=/work/build-linoxs ARCH=um SUBARCH=arm64 LLVM=1"
mkdir -p /work/build-linoxs
if [ "\${TARGET:-}" = "" ]; then
	\$M defconfig >/dev/null
	# Later lines win for a repeated symbol, so fragments override defconfig.
	cat /out/linoxs.config /out/linoxs-host.config >>/work/build-linoxs/.config
	\$M olddefconfig >/dev/null 2>&1
	grep -q '^CONFIG_UML_HOST_LINOXS=y' /work/build-linoxs/.config || { echo "UML_HOST_LINOXS did not stick"; exit 1; }
	\$M -j\$(nproc) vmlinux >/out/build.log 2>&1 || { grep -E "error|undefined" /out/build.log | sort | uniq -c | sort -rn | head -60; echo "BUILD FAILED"; exit 1; }
	cp /work/build-linoxs/vmlinux /out/linux.elf
	cp /work/build-linoxs/.config /out/config
	echo "BUILD OK"
else
	\$M \$TARGET
fi
INNER

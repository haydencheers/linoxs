# SPDX-License-Identifier: GPL-2.0
# Runs inside an arm64 Debian 13 container (Linux 7.2 needs clang >= 17; Debian 12 has 14) (see build.sh). Builds the pinned
# arm64 UML port, makes an Alpine ext4 root and boots it once.
# /work is a container volume (case-sensitive, kept between runs) holding the
# source and build; /out is a Mac folder that receives the results.
set -eu

COMMIT=32e5e10b81d8882bdaf77b71e4106a941840c750
ALPINE=https://dl-cdn.alpinelinux.org/alpine/v3.21/releases/aarch64/alpine-minirootfs-3.21.0-aarch64.tar.gz
JOBS=${JOBS:-$(nproc)}
cd /work

echo "== packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
	clang lld llvm make bc flex bison libc6-dev ca-certificates curl \
	e2fsprogs xz-utils perl python3 >/dev/null

if [ ! -f src/.complete ]; then
	echo "== source $COMMIT"
	rm -rf src && mkdir src
	curl -fsSL "https://codeload.github.com/zalexdev/linux-um-arm64/tar.gz/$COMMIT" -o src.tgz
	tar -xzf src.tgz -C src --strip-components=1
	rm src.tgz
	touch src/.complete
fi

echo "== build (-j$JOBS)"
cd src
# Always regenerate: defconfig, then the linoxs fragment, then resolve.
# Options the fragment asks for that Kconfig dropped (not available on UML,
# or missing dependencies) are recorded rather than silently lost.
make ARCH=um SUBARCH=arm64 LLVM=1 defconfig >/dev/null
if [ -f /out/linoxs.config ]; then
	ARCH=um SUBARCH=arm64 LLVM=1 scripts/kconfig/merge_config.sh -m .config /out/linoxs.config >/dev/null
	make ARCH=um SUBARCH=arm64 LLVM=1 olddefconfig >/dev/null
	: >/out/config-dropped.txt
	grep '^CONFIG_' /out/linoxs.config | while IFS= read -r want; do
		grep -qx "$want" .config || echo "$want  (got: $(grep -E "^(# )?${want%%=*}[= ]" .config || echo absent))" >>/out/config-dropped.txt
	done
	echo "config: $(wc -l </out/config-dropped.txt) requested options dropped (see config-dropped.txt)"
fi
make ARCH=um SUBARCH=arm64 LLVM=1 -j"$JOBS" >/out/build.log 2>&1 ||
	{ tail -30 /out/build.log; echo "VERDICT FAIL build"; exit 1; }
cp linux .config /work/
cp linux /out/linux
cp .config /out/config
cd /work

if [ ! -f alpine.ext4 ]; then
	echo "== rootfs"
	rm -rf rootfs && mkdir rootfs
	curl -fsSL "$ALPINE" | tar -xz -C rootfs
	cat >rootfs/linoxs-init <<'EOF'
#!/bin/sh
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t tmpfs tmp /tmp
echo "UML_BOOT_OK"
uname -a
# fork, exec, pipe, signal, exit status
n=$(seq 1 1000 | sh -c 'cat | wc -l')
[ "$n" = 1000 ] && echo "PIPE_OK" || echo "PIPE_BAD $n"
sh -c 'kill -TERM $$'; [ $? = 143 ] && echo "SIGNAL_OK" || echo "SIGNAL_BAD"
echo "PAGESIZE $(getconf PAGESIZE 2>/dev/null || echo ?)"
poweroff -f
EOF
	chmod +x rootfs/linoxs-init
	mkfs.ext4 -q -d rootfs alpine.ext4 256M
fi

echo "== boot"
# UML wants its RAM file on tmpfs; /dev/shm may be too small in a container.
export TMPDIR=/tmp
timeout 180 /work/linux mem=512M ubd0=alpine.ext4 root=/dev/ubda rw \
	init=/linoxs-init con=null con0=null,fd:1 seccomp=on >boot.log 2>&1 || true
cp boot.log /out/boot.log
grep -E '_OK|_BAD|PAGESIZE|Linux version' boot.log || true
if grep -q UML_BOOT_OK boot.log; then
	echo "VERDICT PASS"
else
	tail -30 boot.log
	echo "VERDICT FAIL"
fi

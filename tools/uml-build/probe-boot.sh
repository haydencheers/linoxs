# SPDX-License-Identifier: GPL-2.0
# Runs inside a debian:13 container (same glibc the UML kernel was built
# against; see probes.sh). Packs the probe workloads into the Debian tree,
# makes an ext4 image, boots the UML kernel on it and reports each verdict.
set -eu
export DEBIAN_FRONTEND=noninteractive
command -v mkfs.ext4 >/dev/null || {
	apt-get update -qq && apt-get install -y -qq --no-install-recommends e2fsprogs >/dev/null
}
cd /work
[ -x /work/linux ] || { echo "no kernel: run build.sh first"; exit 1; }
[ -f deb-root/.complete ] || { echo "no rootfs"; exit 1; }

rm -rf deb-root/linoxs
mkdir -p deb-root/linoxs/probes
for wl in /bench/workloads/0[1-7]-*.sh; do
	{
		echo "{"
		echo "LINOXS_STRACE=0"
		cat /bench/lib.sh "$wl"
		echo "} </dev/null"
	} >"deb-root/linoxs/probes/$(basename "$wl")"
done

cat >deb-root/linoxs/init <<'EOF'
#!/bin/sh
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin HOME=/root
mount -t proc proc /proc
mount -t sysfs sys /sys
mount -t devtmpfs dev /dev 2>/dev/null
mkdir -p /dev/pts /dev/shm
mount -t devpts devpts /dev/pts
mount -t tmpfs tmp /tmp
mount -t tmpfs run /run
mount -t cgroup2 none /sys/fs/cgroup
mount -t tracefs none /sys/kernel/tracing 2>/dev/null
mount -t debugfs none /sys/kernel/debug 2>/dev/null
hostname uml
ip link set lo up
echo "LINOXS_UML_READY $(uname -r) pagesize=$(getconf PAGESIZE)"
for p in /linoxs/probes/*.sh; do
	echo "== PROBE $(basename "$p" .sh)"
	timeout 300 sh "$p" </dev/null 2>&1
	echo "== END rc=$?"
done
echo "LINOXS_UML_DONE"
poweroff -f
EOF
chmod +x deb-root/linoxs/init

echo "== image"
rm -f probes.ext4
mkfs.ext4 -q -F -d deb-root probes.ext4 4G

echo "== boot"
export TMPDIR=/tmp
timeout 2400 /work/linux mem=2G ubd0=probes.ext4 root=/dev/ubda rw \
	init=/linoxs/init con=null con0=null,fd:1 seccomp=on \
	>/out/probes-boot.log 2>&1 || true

grep -E '^LINOXS_UML_READY|^LINOXS_UML_DONE' /out/probes-boot.log || echo "guest did not finish"
echo "== verdicts"
awk '
	/^== PROBE / { name = $3; v = "" }
	/^LINOXS_VERDICT=/ { v = $0; sub(/^LINOXS_VERDICT=/, "", v) }
	/^== END/ { printf "%-22s %s\n", name, (v == "" ? "FAIL no verdict (" $3 ")" : v) }
' /out/probes-boot.log

# SPDX-License-Identifier: GPL-2.0
# Runs inside a debian:12 container with all capabilities (see probes.sh).
# Builds /work/deb-root: a Debian 12 tree with every package the M0 probe
# workloads need, plus the hello-world image saved for offline `docker load`,
# because the UML guest has no network. Done once; kept on the volume.
set -eu
if [ -f /work/deb-root/.complete ]; then
	echo "rootfs: cached"
	exit 0
fi

echo "== packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
	strace gdb python3 redis-server redis-tools docker.io ca-certificates \
	iptables curl bpftrace bubblewrap iproute2 procps >/dev/null

echo "== hello-world image"
for m in $(awk '$2 ~ "^/proc/" { print $2 }' /proc/self/mounts | sort -r); do
	umount -l "$m" 2>/dev/null || true
done
dockerd >/tmp/dockerd.log 2>&1 &
dpid=$!
i=0
until docker info >/dev/null 2>&1; do
	i=$((i + 1)); [ $i -gt 60 ] && { tail -5 /tmp/dockerd.log; exit 1; }; sleep 1
done
docker pull -q hello-world >/dev/null
docker save hello-world >/root/hello-world.tar
kill "$dpid" 2>/dev/null || true
wait 2>/dev/null || true

echo "== copy tree"
rm -rf /work/deb-root
mkdir -p /work/deb-root
tar --one-file-system -C / -cf - \
	--exclude=./proc --exclude=./sys --exclude=./dev --exclude=./tmp \
	--exclude=./run --exclude=./work --exclude=./out --exclude=./var/lib/docker \
	--exclude=./var/cache/apt --exclude=./var/lib/apt/lists . |
	tar -C /work/deb-root -xf -
mkdir -p /work/deb-root/proc /work/deb-root/sys /work/deb-root/dev \
	/work/deb-root/tmp /work/deb-root/run /work/deb-root/var/lib/docker
chmod 1777 /work/deb-root/tmp
touch /work/deb-root/.complete
echo "rootfs: $(du -sh /work/deb-root | cut -f1)"

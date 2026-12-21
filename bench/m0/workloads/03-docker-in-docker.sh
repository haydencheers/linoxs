# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: yes
#
# dockerd inside the guest pulls and runs hello-world: overlayfs, cgroups,
# network namespaces, veth, netfilter all at once. Needs registry access.

apt_install docker.io ca-certificates
unmask_proc

dockerd >/tmp/dockerd.log 2>&1 &
i=0
until docker info >/dev/null 2>&1; do
	i=$((i + 1))
	[ $i -gt 60 ] && fail "dockerd did not start: $(tail -2 /tmp/dockerd.log)"
	sleep 1
done
metric storage_driver "$(docker info --format '{{.Driver}}' 2>/dev/null)"
metric cgroup_version "$(docker info --format '{{.CgroupVersion}}' 2>/dev/null)"

# Offline guests (the UML probe image) carry the image as a saved tarball.
if [ -f /root/hello-world.tar ]; then
	docker load </root/hello-world.tar >/dev/null 2>&1 || fail "docker load failed"
fi

out=$(docker run --rm hello-world 2>&1)
echo "$out" | grep -q 'Hello from Docker' ||
	fail "docker run failed: $(echo "$out" | tail -1)"

pass "dockerd runs hello-world"

# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: yes
#
# A cgroup v2 memory limit is enforced: a process that touches 256 MB in a
# 64 MB cgroup is OOM-killed, and memory.events records it. (Replaces the
# "systemd as PID 1" idea: this tests the kernel feature systemd relies on,
# without depending on how each runtime starts an init.)

apt_install python3

cg=/sys/fs/cgroup
[ -f $cg/cgroup.controllers ] || mount -t cgroup2 none $cg 2>/dev/null
[ -f $cg/cgroup.controllers ] || fail "no cgroup v2 mounted"
grep -qw memory $cg/cgroup.controllers || fail "memory controller not available"

# cgroup v2 forbids enabling controllers for children while processes sit in
# the parent, so move everything into a leaf first.
mkdir -p $cg/linoxs-init $cg/linoxs-test || fail "cannot create cgroups"
for p in $(cat $cg/cgroup.procs); do echo "$p" >$cg/linoxs-init/cgroup.procs 2>/dev/null; done
echo +memory >$cg/cgroup.subtree_control 2>/tmp/cg || fail "cannot enable memory controller: $(cat /tmp/cg)"
echo 64M >$cg/linoxs-test/memory.max || fail "cannot set memory.max"
echo 0 >$cg/linoxs-test/memory.swap.max 2>/dev/null

sh -c "echo \$\$ >$cg/linoxs-test/cgroup.procs &&
	exec python3 -c 'b = b\"x\" * (256 << 20); print(\"ALLOCATED\")'" >/tmp/oom 2>&1
rc=$?
kills=$(sed -n 's/^oom_kill //p' $cg/linoxs-test/memory.events)
metric rc "$rc"; metric oom_kill "${kills:-?}"
grep -q ALLOCATED /tmp/oom && fail "256 MB allocated inside a 64 MB limit"
[ "${kills:-0}" -ge 1 ] || fail "no oom_kill recorded (rc=$rc)"

pass "memory limit enforced by OOM kill"

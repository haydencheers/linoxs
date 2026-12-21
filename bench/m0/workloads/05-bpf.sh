# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: yes
#
# An eBPF program is loaded, attached and actually runs: bpftrace counts
# getppid syscalls made by a burst of shells. Carrick validates BPF programs
# but never executes them.
#
# Note for linoxs itself: this needs the UML build to have BPF syscall,
# tracepoints and BPF_EVENTS; check in task 0.12.

apt_install bpftrace

if [ ! -d /sys/kernel/tracing/events ] && [ ! -d /sys/kernel/debug/tracing/events ]; then
	mount -t tracefs nodev /sys/kernel/tracing 2>/dev/null ||
		mount -t debugfs nodev /sys/kernel/debug 2>/dev/null
fi

bpftrace -e 'tracepoint:syscalls:sys_enter_getppid { @n = count(); }
             interval:s:4 { exit(); }' >/tmp/bt 2>&1 &
bt=$!
sleep 2
i=0
while [ $i -lt 50 ]; do sh -c 'echo $PPID' >/dev/null; i=$((i + 1)); done
wait $bt

grep -qE '^@n: [1-9]' /tmp/bt ||
	fail "bpftrace counted nothing: $(tail -2 /tmp/bt | tr '\n' ' ')"
metric getppid_seen "$(sed -n 's/^@n: //p' /tmp/bt)"

pass "BPF program attached and ran"

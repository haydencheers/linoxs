# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: no
#
# Debugging: strace follows a child and sees execve; gdb starts a program and
# single-steps one instruction. Carrick: ptrace(2) is mostly ENOSYS.

apt_install strace gdb

strace -f -o /tmp/st sh -c 'echo hi >/dev/null' >/dev/null 2>&1 ||
	fail "strace exited non-zero: $(tail -1 /tmp/st 2>/dev/null)"
grep -q 'execve(' /tmp/st || fail "strace recorded no execve"
metric strace_lines "$(wc -l </tmp/st)"

out=$(gdb -batch -ex starti -ex stepi -ex 'info registers pc' /bin/true 2>&1)
echo "$out" | grep -q '^pc ' ||
	fail "gdb could not single-step: $(echo "$out" | tail -1)"

pass "strace and gdb single-step work"

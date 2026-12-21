# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: yes
#
# Sandboxing must actually isolate and actually restrict:
#  - bubblewrap with all namespaces: outside processes and interfaces hidden
#  - seccomp strict mode: a forbidden syscall kills the process
# Carrick accepts seccomp as a no-op and supports namespaces partially.

apt_install bubblewrap iproute2 python3
unmask_proc

# Markers that exist only outside the sandbox: a process, and a network
# interface. Creating the interface (veth) makes the network check work the
# same on every kernel, whatever default devices a new namespace gets (IPv6
# adds sit0), and even where there is no other interface (UML).
sleep 300 &
outside=$!
if ip link add linoxs-out type veth peer name linoxs-peer 2>/dev/null; then
	iface=linoxs-out
else
	iface=$(ip -o link | awk -F': ' '$2 != "lo" { sub(/@.*/, "", $2); print $2; exit }')
fi
[ -n "$iface" ] || fail "no outside network interface to test against (veth unavailable)"
metric ns_outside_iface "$iface"

out=$(bwrap --unshare-all --die-with-parent --ro-bind / / --proc /proc --dev /dev \
	sh -c "echo pid=\$\$
		[ -e /proc/$outside ] && echo outside_pid=visible || echo outside_pid=hidden
		ip -o link show $iface >/dev/null 2>&1 && echo outside_if=visible || echo outside_if=hidden" 2>&1) ||
	fail "bwrap failed: $(echo "$out" | tail -1)"
kill $outside 2>/dev/null
ip link del linoxs-out 2>/dev/null
pid=$(echo "$out" | sed -n 's/^pid=//p')
seen_pid=$(echo "$out" | sed -n 's/^outside_pid=//p')
seen_if=$(echo "$out" | sed -n 's/^outside_if=//p')
metric ns_pid "$pid"; metric ns_outside_pid "$seen_pid"; metric ns_outside_if "$seen_if"
[ "${pid:-99}" -le 2 ] || fail "not in a new PID namespace (pid=$pid)"
[ "$seen_pid" = hidden ] || fail "PID namespace shows an outside process ($outside)"
[ "$seen_if" = hidden ] || fail "network namespace shows outside interface $iface"

# 22 = PR_SET_SECCOMP, 1 = SECCOMP_MODE_STRICT: only read/write/exit/sigreturn.
out=$(python3 -c '
import ctypes, os
r = ctypes.CDLL(None, use_errno=True).prctl(22, 1, 0, 0, 0)
os.write(1, b"prctl=%d\n" % r)
os.getpid()
os.write(1, b"ESCAPED\n")
' 2>&1)
rc=$?
metric seccomp_rc "$rc"
echo "$out" | grep -q '^prctl=0$' || fail "seccomp strict mode not accepted: $out"
echo "$out" | grep -q ESCAPED && fail "seccomp accepted but not enforced"
[ "$rc" -eq 137 ] || fail "expected SIGKILL (137), got $rc"

pass "namespaces isolate and seccomp enforces"

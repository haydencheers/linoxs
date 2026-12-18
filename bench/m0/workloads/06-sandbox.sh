# image: debian:12
# kind: probe
# privileged: yes
#
# Sandboxing must actually isolate and actually restrict:
#  - bubblewrap with all namespaces: few PIDs visible, only loopback network
#  - seccomp strict mode: a forbidden syscall kills the process
# Carrick accepts seccomp as a no-op and supports namespaces partially.

apt_install bubblewrap iproute2 python3
unmask_proc

sleep 300 &
outside=$!
out=$(bwrap --unshare-all --die-with-parent --ro-bind / / --proc /proc --dev /dev \
	sh -c "echo pid=\$\$; [ -e /proc/$outside ] && echo outside=visible || echo outside=hidden; echo links=\$(ip -o link | wc -l)" 2>&1) ||
	fail "bwrap failed: $(echo "$out" | tail -1)"
kill $outside 2>/dev/null
pid=$(echo "$out" | sed -n 's/^pid=//p')
seen=$(echo "$out" | sed -n 's/^outside=//p')
links=$(echo "$out" | sed -n 's/^links=//p')
metric ns_pid "$pid"; metric ns_outside_pid "$seen"; metric ns_links "$links"
[ "${pid:-99}" -le 2 ] || fail "not in a new PID namespace (pid=$pid)"
[ "$seen" = hidden ] || fail "PID namespace shows an outside process ($outside)"
[ "${links:-99}" -eq 1 ] || fail "network namespace not empty ($links links)"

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

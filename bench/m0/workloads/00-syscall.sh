# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: baseline
# privileged: no
#
# Cost of a trivial syscall (getppid via RawSyscall: one svc, no Go runtime
# involvement). This is the number M1's trap round trip is compared with.

# Source: bench/m0/image/go/syscall/main.go, prebuilt into the image (image/build.sh).
[ -x /opt/linoxs/syscall ] || fail "prebuilt /opt/linoxs/syscall missing (wrong image?)"
core /opt/linoxs/syscall || fail "benchmark exited non-zero"
pass "measured"

# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: baseline
# privileged: no
#
# Static Go HTTP server plus an in-guest load generator over loopback:
# 50 keep-alive clients, 50,000 requests. Exercises the scheduler, futexes,
# epoll and TCP. (Port publishing to the Mac is tested separately later.)

# Source: bench/m0/image/go/httpload/main.go, prebuilt into the image (image/build.sh).
[ -x /opt/linoxs/httpload ] || fail "prebuilt /opt/linoxs/httpload missing (wrong image?)"
core /opt/linoxs/httpload || fail "load test had errors"
pass "measured"

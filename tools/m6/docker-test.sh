#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# dockerd, containerd and runc from the docker:dind image inside linoxs
# (plan 6.6, B.2). Needs the network (Docker Hub). PASS/FAIL per check.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
out=$(tools/lib/timeout.pl 300 build/host/linoxs run -m 3G --image docker:dind -v "$root/tools/m6:/t:ro" \
	--entrypoint sh /t/docker-guest.sh </dev/null 2>&1)
echo "$out"
if [ "$(echo "$out" | grep -c '^PASS')" = 8 ] && ! echo "$out" | grep -q '^FAIL'; then echo PASS; else echo FAIL; exit 1; fi

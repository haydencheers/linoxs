#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M2 exit test: the UML kernel, running as a macOS process, mounts an ext4
# root and panics only because init cannot run (there is no userspace
# backend until M3).
#
#   tools/m2/boot-test.sh            build the host, make the root image if
#                                    needed, boot, check the log
#
# Needs build/uml-linoxs/linux.elf (tools/uml-build/linoxs-kernel.sh).
# PASS requires, in order:
#   "VFS: Mounted root (ext4 filesystem)"
#   "No working init found"
# and that the process ended by itself (no timeout).
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
kernel=build/uml-linoxs/linux.elf
log=build/m2/boot.log
[ -f "$kernel" ] || { echo "FAIL: no $kernel; run tools/uml-build/linoxs-kernel.sh"; exit 1; }

make -s -C host >/dev/null
tools/m2/make-rootfs.sh >/dev/null

start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
set +e
tools/lib/timeout.pl "${TIMEOUT:-60}" \
	build/host/linoxs-vm --kernel "$kernel" \
	mem=256M ubd0=build/m2/root.ext4 root=/dev/ubda \
	con=null con0=fd:0,fd:1 ssl=null </dev/null >"$log" 2>&1
status=$?
set -e
end=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')

mounted=$(grep -a -n 'VFS: Mounted root (ext4 filesystem)' "$log" | head -1 | cut -d: -f1)
noinit=$(grep -a -n 'No working init found' "$log" | head -1 | cut -d: -f1)
secs=$(echo "$end - $start" | bc)

echo "exit status $status after ${secs}s; log: $log"
if [ "$status" = 124 ]; then
	echo "FAIL: timed out"
	exit 1
fi
if [ -n "$mounted" ] && [ -n "$noinit" ] && [ "$mounted" -lt "$noinit" ]; then
	grep -a -m1 'VFS: Mounted root' "$log"
	grep -a -m1 'Kernel panic' "$log"
	echo "PASS: M2 exit test"
	exit 0
fi
echo "FAIL: expected a mounted ext4 root, then 'No working init found'"
tail -20 "$log"
exit 1

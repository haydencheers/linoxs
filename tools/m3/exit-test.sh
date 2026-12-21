#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M3 exit test: boot linoxs on build/m3/root.ext4, whose /sbin/init
# (tools/m3/init.sh) runs the programs in tools/m3/tests -- fork/exec,
# pipes, signals, copy-on-write, preemption, BusyBox shell -- as Linux
# processes under Hypervisor.framework, then powers off.
# PASS: every program ran and exited 0, and linoxs exited 0 (clean power
# off) within TIMEOUT seconds (default 180). Log: build/m3/run.log.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
kernel=${LINOXS_KERNEL:-build/uml-linoxs/linux.elf}
log=build/m3/run.log
make -s -C host >/dev/null
[ -n "${SKIP_ROOTFS:-}" ] || tools/m3/make-rootfs.sh >/dev/null 2>&1

start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
set +e
tools/lib/timeout.pl "${TIMEOUT:-180}" \
	build/host/linoxs-vm --kernel "$kernel" \
	mem=256M ${NCPUS:+ncpus=$NCPUS} ubd0=build/m3/root.ext4 root=/dev/ubda rw \
	con=null con0=fd:0,fd:1 ssl=null </dev/null >"$log" 2>&1
status=$?
set -e
end=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
secs=$(echo "$end - $start" | bc)

pass=$(grep -a -c '^PASS ' "$log" || true)
fail=$(grep -a -c '^FAIL ' "$log" || true)
programs=$(grep -a -c '^== /m3/.* exit ' "$log" || true)
summary=$(grep -a '^M3: .* failed' "$log" | tr -d '\r' || true)
echo "linoxs exit status $status after ${secs}s; $programs programs, $pass checks passed, $fail failed; log: $log"
grep -a '^FAIL \|exit [1-9][0-9]*$' "$log" || true
if [ "$status" = 0 ] && [ "$fail" = 0 ] && [ "$programs" -ge 6 ] &&
   [ "$summary" = "M3: 0 test program(s) failed" ]; then
	echo PASS
else
	echo FAIL
	exit 1
fi

#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# /sbin/init for the M3 root file system: run every test in /m3, report,
# power off. tools/m3/run-tests.sh reads the "M3:" lines.
export PATH=/bin:/sbin:/usr/bin
echo "M3: init running as pid $$"
mount -t proc proc /proc
mount -t tmpfs tmpfs /tmp
failed=0
for t in /m3/*; do
	[ -x "$t" ] || continue
	echo "== $t"
	"$t"
	s=$?
	[ $s = 0 ] || failed=$((failed + 1))
	echo "== $t exit $s"
done
echo "M3: $failed test program(s) failed"
poweroff -f

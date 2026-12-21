#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Inside the LTP root: run the tests listed in $RES/list ("tag command..."
# lines, from LTP's runtest files), starting at line $FROM (1-based).
# Prints "START n tag" before and "END n tag status seconds" after each
# test on stdout (the host keeps these; on linoxs they reach the host at
# once, so a kernel crash still leaves the test that caused it). Output of
# tests that do not pass goes to $RES/logs/tag.log.
RES=${RES:-/results}
FROM=${FROM:-1}
TO=${TO:-900}
export LTPROOT=/opt/ltp TMPDIR=/tmp LTP_TIMEOUT_MUL=${LTP_TIMEOUT_MUL:-4}
export PATH=/opt/ltp/testcases/bin:/usr/sbin:/usr/bin:/sbin:/bin
mkdir -p "$RES/logs"
n=0
while read -r tag cmd; do
	n=$((n + 1))
	[ $n -lt "$FROM" ] && continue
	# several VMs share the list: mkdir succeeds for only one of them
	[ -z "${CLAIM:-}" ] || mkdir "$CLAIM/$n" 2>/dev/null || continue
	echo "START $n $tag"
	d=$(mktemp -d /tmp/ltp.XXXXXX)
	t0=$(date +%s)
	(cd "$d" && timeout -s KILL $TO sh -c "$cmd") </dev/null >/tmp/ltp.out 2>&1
	s=$?
	echo "END $n $tag $s $(( $(date +%s) - t0 ))"
	if [ $s != 0 ] && [ $s != 32 ]; then
		cp /tmp/ltp.out "$RES/logs/$tag.log"
		sync
	fi
	rm -rf "$d" 2>/dev/null
done <"$RES/list"
echo "ALLDONE $n"

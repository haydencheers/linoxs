#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M1 exit tests: run every guest program under every shim mode and check the
# exit status (and, for hello, the output). Prints PASS/FAIL per case.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
"$here/build.sh" >/dev/null 2>&1 || { echo "build failed"; exit 1; }
B="$root/build/hvf-trap/hvf-trap"
G="$root/build/guest"
fails=0
check() { # mode name expected-status [args...]
	mode=$1 name=$2 want=$3
	shift 3
	got_out=$("$B" --shim "$mode" "$G/$name" "$@" 2>&1)
	got=$?
	ok=1
	[ "$got" = "$want" ] || ok=0
	if [ "$name" = hello ] && [ "$got_out" != "hello from EL0 under HVF" ]; then ok=0; fi
	if [ $ok = 1 ]; then
		echo "PASS $mode $name (status $got)"
	else
		echo "FAIL $mode $name: status $got, want $want"
		echo "$got_out" | sed 's/^/    /'
		fails=$((fails + 1))
	fi
}
for mode in plain framed framed-fp; do
	check $mode hello 0
	check $mode sysret 0 a "b c"
	check $mode regs 0
	check $mode demand 0
	check $mode tlb 0
	check $mode segv 139
	check $mode kprobe 139
	check $mode bench 0 10000
done
# Negative control: without TLB invalidation the tlb test must fail.
if "$B" --skip-tlbi "$G/tlb" >/dev/null 2>&1; then
	echo "FAIL tlb --skip-tlbi passed: the test cannot see stale TLB entries"
	fails=$((fails + 1))
else
	echo "PASS tlb --skip-tlbi fails as it should"
fi
echo "$fails failure(s)"
[ $fails = 0 ]

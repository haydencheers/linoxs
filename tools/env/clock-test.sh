#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# The time of day after the Mac's sleep, without one: the clock is set two
# hours back by hand, and LINOXS_TEST_SLEEP has the host say that the Mac
# slept. sleep-test.py does it with a real sleep.
#
#   tools/env/clock-test.sh
#
# LINOXS_HOME needs alpine:3.21, or a network (default build/m6/store2).
# Prints PASS/FAIL per check, then PASS or FAIL; exit status 1 on a failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
X=$root/build/host/linoxs; fails=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-clock.XXXXXX"); trap 'rm -r "$tmp"' EXIT
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
# Prints the time before (set back), then after 11 s, and how long those were
# by the clock that must not jump. $1: what runs meanwhile
guest() { echo 'date -s "@$(($(date +%s) - 7200))" >/dev/null || echo cannot; '"$1"'
	a=$(cut -d. -f1 /proc/uptime); echo "set $(date +%s)"; sleep 11; echo "now $(date +%s)"
	echo "took $(($(cut -d. -f1 /proc/uptime) - a))"; dmesg | grep -c "the Mac has slept"'; }
run() { # NAME SLEEP-AFTER MEANWHILE
	LINOXS_TEST_SLEEP=$2 tools/lib/timeout.pl 60 "$X" run --rm --privileged --no-net alpine:3.21 sh -c "$(guest "$3")" </dev/null >"$tmp/$1" 2>&1
	date +%s >"$tmp/$1.mac"
}
run idle 4 : & run busy 4 'while :; do :; done &' & run none 0 : & wait
off() { # NAME: seconds behind the Mac
	echo $(($(cat "$tmp/$1.mac") - $(sed -n 's/^now //p' "$tmp/$1")))
}
near() { [ "$1" -ge -1 ] && [ "$1" -le 2 ] && echo right || echo "$1 s behind"; }
for m in idle busy; do
	check "$m: the clock is right again after a sleep" "$(near "$(off $m)")" right
	check "$m: told once" "$(tail -1 "$tmp/$m")" 1
	t=$(sed -n 's/^took //p' "$tmp/$m"); check "$m: a sleep of 11 s took that long" "$([ "$t" -ge 10 ] && [ "$t" -le 12 ] && echo yes || echo "$t")" yes
done
o=$(off none); check "no sleep of the Mac: a clock set by hand is left alone" "$([ "$o" -ge 7199 ] && [ "$o" -le 7203 ] && echo yes || echo "$o")" yes
[ $fails = 0 ] && echo PASS || { echo FAIL; cat "$tmp/idle"; exit 1; }

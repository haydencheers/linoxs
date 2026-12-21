#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# ltp.sh linoxs|ref SUITE...: run LTP runtest suites (e.g. syscalls mm)
# from the root /Volumes/linoxs-cs/roots/debian13-ltp (make-ltp-root.sh).
#
#   linoxs: under build/host/linoxs run (16 KiB pages). A test that kills or
#           hangs the VM is recorded as CRASH and the run goes on in a new
#           VM from the next test.
#   ref:    chrooted in an Apple container VM (Linux 6.18, 4 KiB pages).
#
# JOBS=N (linoxs only, default 1): N VMs at once, each taking the next test
# nobody has taken. Each VM may use 4 GB. Rerun anything surprising with
# JOBS=1: some tests measure time.
#
# Results: build/m5/ltp/SIDE/{list,events,results.tsv,logs/}. results.tsv
# has "n tag result status seconds"; result is PASS, CONF (all subtests
# skipped), FAIL, BROK, TIMEOUT, NOTFOUND (exit 127), SIGNAL (killed by a
# signal) or CRASH.
# ltp.sh results SIDE only rebuilds results.tsv from the events.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
side=$1; shift
R=${ROOT:-/Volumes/linoxs-cs/roots/debian13-ltp}
"$root/tools/source-disk.sh" "$R"
out=$root/build/m5/ltp/$side

summarise() {
	awk '
	function res(s) {
		if (s == 0) return "PASS"
		if (s == 32) return "CONF"
		if (s == 137) return "TIMEOUT"
		if (s == 127) return "NOTFOUND"
		if (s > 128 && s < 160) return "SIGNAL"
		if (int(s / 2) % 2 == 1) return "BROK"
		return "FAIL"
	}
	/^START / { tag[$2] = $3 }
	/^END /   { print $2 "\t" $3 "\t" res($4) "\t" $4 "\t" $5 }
	/^CRASH / { print $2 "\t" tag[$2] "\tCRASH\t-\t-" }
	' "$1/events" | sort -n -u >"$1/results.tsv"
	cut -f3 "$1/results.tsv" | sort | uniq -c | sort -rn
}

if [ "$side" = results ]; then
	summarise "$root/build/m5/ltp/$1"
	exit
fi

rm -rf "$out"
mkdir -p "$out/logs"
: >"$out/list"
for s in "$@"; do
	grep -v -E '^[[:space:]]*(#|$)' "$R/opt/ltp/runtest/$s" >>"$out/list"
done
total=$(wc -l <"$out/list" | tr -d ' ')
cp "$root/tools/m5/ltp-guest.sh" "$out/"
: >"$out/events"
echo "$side: $total tests from $*"

if [ "$side" = ref ]; then
	container run --rm --cap-add ALL -m 4G -c 4 -v "$R:/r" -v "$out:/results" debian:13 sh -c '
		mkdir -p /r/dev /r/proc /r/sys /r/tmp /r/results &&
		mount -t proc proc /r/proc && mount -t sysfs sys /r/sys &&
		mount --rbind /dev /r/dev && mount -t tmpfs tmp /r/tmp &&
		mount --bind /results /r/results &&
		chroot /r sh /results/ltp-guest.sh' </dev/null >>"$out/events" 2>&1
else
	mkdir "$out/claim"
	worker() {
	events=$out/events.$1 from=1
	: >"$events"
	while [ "$from" -le "$total" ]; do
		"$root/tools/lib/timeout.pl" 21600 "$root/build/host/linoxs" run -m 4G --no-cwd --no-net \
			--root "$R" -v "$out:/results" -e FROM=$from -e CLAIM=/results/claim \
			sh /results/ltp-guest.sh </dev/null 2>&1 | tr -d '\r' >>"$events"
		grep -q '^ALLDONE' "$events" && break
		last=$(grep -E '^START ' "$events" | tail -1 | awk '{print $2}')
		[ -n "$last" ] || { echo "no progress; stopping"; break; }
		if ! grep -q "^END $last " "$events"; then
			echo "CRASH $last" >>"$events"
			echo "  test $last ($(sed -n "${last}p" "$out/list" | awk '{print $1}')) took the VM down; continuing"
		fi
		from=$((last + 1))
	done
	}
	j=1
	while [ $j -le "${JOBS:-1}" ]; do worker $j & j=$((j + 1)); done
	wait
	cat "$out"/events.* >"$out/events"
fi
summarise "$out"

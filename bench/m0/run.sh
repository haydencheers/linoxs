#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M0 workload driver. Runs each workload in a fresh container on one runtime
# and records verdicts and timings.
#
#   bench/m0/run.sh <runtime> [workload-name-prefix ...]
#
#   runtime: container   Apple container (real Linux kernel in a light VM)
#            carrick     Carrick (syscall translation, no Linux kernel)
#
#   env:  REPS=n            repetitions for baselines (default 5; probes run once)
#         LINOXS_STRACE=1   count syscalls instead of timing (use on 'container')
#         TIMEOUT=s         per-run limit in seconds (default 900)
#         CARRICK=path      carrick binary (default: carrick on PATH)
#         RUN_ARGS="..."    extra args for every run; PRIV_ARGS="..." for
#                           workloads marked privileged
#
# Each workload starts with header comments the driver reads:
#   # image: debian:12
#   # kind: probe|baseline
#   # privileged: yes|no
#
# Output: results/m0/<timestamp>-<runtime>/{env.txt,summary.tsv,*.log}
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
runtime=${1:?usage: run.sh <container|carrick> [workload ...]}
shift
reps=${REPS:-5}
timeout_s=${TIMEOUT:-900}
wdir=${WORKLOADS:-$here/workloads}

case "$runtime" in
container)
	# 4 CPUs / 4 GB: Apple container's defaults are smaller than some
	# workloads need. Same sizes for every run, so timings compare.
	run_prefix="container run -i --rm -c 4 -m 4G"
	# Apple container 1.8 has no --privileged; each container is its own
	# VM, so all capabilities is the equivalent.
	priv_args=${PRIV_ARGS:---cap-add ALL}
	;;
carrick)
	# Most permissive settings on every run, so a failure cannot be a
	# Docker-style policy denial: all capabilities, and Carrick's model of
	# Docker's default seccomp profile switched off.
	# Carrick ignores "--cap-add ALL", so every capability is named.
	caps=""
	for c in CHOWN DAC_OVERRIDE DAC_READ_SEARCH FOWNER FSETID KILL SETGID \
		SETUID SETPCAP LINUX_IMMUTABLE NET_BIND_SERVICE NET_BROADCAST \
		NET_ADMIN NET_RAW IPC_LOCK IPC_OWNER SYS_MODULE SYS_RAWIO \
		SYS_CHROOT SYS_PTRACE SYS_PACCT SYS_ADMIN SYS_BOOT SYS_NICE \
		SYS_RESOURCE SYS_TIME SYS_TTY_CONFIG MKNOD LEASE AUDIT_WRITE \
		AUDIT_CONTROL SETFCAP MAC_OVERRIDE MAC_ADMIN SYSLOG WAKE_ALARM \
		BLOCK_SUSPEND AUDIT_READ PERFMON BPF CHECKPOINT_RESTORE; do
		caps="$caps --cap-add $c"
	done
	run_prefix="${CARRICK:-carrick} run -i --rm$caps --security-opt seccomp=unconfined"
	priv_args=${PRIV_ARGS:-}
	;;
selftest)
	# Tests the driver itself on the Mac: ignores the image, runs sh here.
	run_prefix="$here/selftest/fake-runtime.sh"
	priv_args=
	;;
*)
	echo "unknown runtime: $runtime" >&2
	exit 2
	;;
esac

ns() { perl -MTime::HiRes=time -e 'printf "%d\n", time() * 1e9'; }
header() { sed -n "s/^# $1: *//p" "$2" | head -1; }

stamp=$(date +%Y%m%d-%H%M%S)
out="$root/results/m0/$stamp-$runtime"
mkdir -p "$out"

{
	echo "date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
	echo "runtime: $runtime"
	echo "hardware: $(sysctl -n machdep.cpu.brand_string), $(sysctl -n hw.ncpu) cpus, $(( $(sysctl -n hw.memsize) / 1073741824 )) GB"
	echo "macos: $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
	case "$runtime" in
	container) echo "tool: $(container --version 2>&1 | head -1)" ;;
	carrick) echo "tool: $(${CARRICK:-carrick} --version 2>&1 | head -1)" ;;
	selftest) echo "tool: selftest" ;;
	esac
	echo "strace_mode: ${LINOXS_STRACE:-0}"
	echo "reps: $reps"
} >"$out/env.txt"

printf 'workload\tkind\trep\tverdict\treason\twall_ns\tcore_ns\n' >"$out/summary.tsv"

if [ $# -eq 0 ]; then
	set -- $(cd "$wdir" && ls *.sh | sed 's/\.sh$//')
fi

for want in "$@"; do
	for wl in "$wdir/$want"*.sh; do
		[ -f "$wl" ] || { echo "no workload matches: $want" >&2; continue; }
		name=$(basename "$wl" .sh)
		image=$(header image "$wl")
		kind=$(header kind "$wl")
		priv=$(header privileged "$wl" | awk '{ print $1 }')
		n=1
		[ "$kind" = baseline ] && n=$reps
		args=${RUN_ARGS:-}
		[ "$priv" = yes ] && args="$args $priv_args"

		i=1
		while [ "$i" -le "$n" ]; do
			log="$out/$name-$i.log"
			echo "== $name ($kind) rep $i/$n on $runtime: $image"
			t0=$(ns)
			# The script arrives on stdin, so wrap it in one { } block:
			# the shell reads it all before running any of it, and
			# commands inside get /dev/null, not the rest of the script.
			# perl alarm survives exec, so it is a portable timeout.
			{
				echo "{"
				echo "LINOXS_STRACE=${LINOXS_STRACE:-0}"
				cat "$here/lib.sh" "$wl"
				echo "} </dev/null"
			} |
				perl -e 'alarm shift; exec @ARGV' "$timeout_s" \
					$run_prefix $args "$image" /bin/sh -s >"$log" 2>&1 || true
			wall=$(( $(ns) - t0 ))

			line=$(grep '^LINOXS_VERDICT=' "$log" | tail -1 || true)
			verdict=${line#LINOXS_VERDICT=}
			verdict=${verdict%% *}
			reason=${line#LINOXS_VERDICT=$verdict}
			reason=${reason# }
			if [ -z "$line" ]; then
				verdict=FAIL
				reason="no verdict (crash, timeout or truncated log)"
			fi
			core=$(sed -n 's/^LINOXS_CORE_NS=//p' "$log" | tail -1)
			printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$name" "$kind" "$i" \
				"$verdict" "$reason" "$wall" "${core:--}" >>"$out/summary.tsv"
			echo "   $verdict $reason"
			i=$((i + 1))
		done
	done
done

echo
echo "results: $out"
column -t -s "$(printf '\t')" "$out/summary.tsv"

#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M1 trap benchmark: RUNS (default 5) runs each of
#   - the trap round trip: tests/guest/bench, N getppid via svc at EL0, with
#       trap-plain      plain shim, host reads only what the stub needs
#       trap-gpr        plain shim, host copies x0-x30 + EL0 sys regs out and
#                       back through hv_vcpu_get/set_reg on every trap
#       trap-all        same plus q0-q31, FPCR, FPSR
#       trap-framed     framed shim: it saves/restores x0-x30 + EL0 sys regs
#                       in guest RAM; host reads the frame as memory
#       trap-framedfp   framed shim, FP/SIMD too
#   - floor: an EL1 hvc loop with no register access (HVF exit+entry only)
#   - native macOS getppid() for reference
# All runs use QOS_CLASS_USER_INTERACTIVE (prefers P-cores); no core pinning
# exists on macOS.
# Writes results/m1/<timestamp>/{env.txt,*.log,summary.txt}.
# Re-summarise saved logs: bench.sh --summary results/m1/<timestamp>
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
N=${N:-1000000}
RUNS=${RUNS:-5}
summ() { # file pattern, distribution name
	for f in "$out"/$1-*.log; do
		awk -v name="$2" '
			index($0, name ": n=") == 1 { on = 1; next }
			on && /^  mean / { mean = $2; med = $6; p99 = $17 }
			on && /batch means/ { bm = $6; on = 0 }
			END { printf "%s mean %s median %s p99 %s batch-median %s (ns)\n", FILENAME, mean, med, p99, bm }' "$f"
	done
}
summary() {
	{
		for m in plain gpr all framed framedfp; do
			echo "== trap round trip (getppid), $m"; summ trap-$m "round trip (exit-to-exit)"
			echo "== time inside hv_vcpu_run, $m"; summ trap-$m "time inside hv_vcpu_run"
		done
		echo "== floor (bare exit/entry)"; summ floor "floor exit-to-exit"
		echo "== native macOS getppid"; summ native "native macOS getppid"
	} | sed "s|$out/||" | tee "$out/summary.txt"
}
if [ "${1:-}" = "--summary" ]; then out=$2; summary; exit; fi
"$here/build.sh" >/dev/null
out="$root/results/m1/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$out"
{
	echo "date: $(date)"
	echo "hw: $(sysctl -n machdep.cpu.brand_string), $(sysctl -n hw.ncpu) cores, $(($(sysctl -n hw.memsize) / 1073741824)) GB"
	echo "macOS: $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
	echo "compiler: $(clang --version | head -1)"
	echo "load: $(sysctl -n vm.loadavg)"
	echo "N=$N RUNS=$RUNS"
} >"$out/env.txt"
cat "$out/env.txt"
B="$root/build/hvf-trap/hvf-trap"
for r in $(seq 1 "$RUNS"); do
	"$B" --bench "$root/build/guest/bench" "$N" >"$out/trap-plain-$r.log" 2>&1
	"$B" --bench --regs gpr "$root/build/guest/bench" "$N" >"$out/trap-gpr-$r.log" 2>&1
	"$B" --bench --regs all "$root/build/guest/bench" "$N" >"$out/trap-all-$r.log" 2>&1
	"$B" --bench --shim framed "$root/build/guest/bench" "$N" >"$out/trap-framed-$r.log" 2>&1
	"$B" --bench --shim framed-fp "$root/build/guest/bench" "$N" >"$out/trap-framedfp-$r.log" 2>&1
	"$B" --floor "$N" >"$out/floor-$r.log" 2>&1
	"$B" --native "$N" >"$out/native-$r.log" 2>&1
done
echo "load after: $(sysctl -n vm.loadavg)" >>"$out/env.txt"
summary

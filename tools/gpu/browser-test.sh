#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Chromium on the Mac's GPU (plan R.12, decision 0025).
#
#   tools/gpu/browser-test.sh
#
# LINOXS_HOME (default build/m6/store2) has or gets the environment `gpu`, as
# for gpu-test.sh, and in it Chromium and Python (needs a network once). Needs
# `brew install mesa`. Shows no windows: takes pictures of what they would
# show. Prints PASS/FAIL per check, with frames a second and the CPU time on
# the Mac, then PASS or FAIL; exit status 1 on any failure. About a minute.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
X=$root/build/host/linoxs; fails=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-browser.XXXXXX")
trap '"$X" stop gpu >/dev/null 2>&1; rm -r "$tmp"' EXIT
check() { # NAME GOT WANT (a pattern)
	# shellcheck disable=SC2053
	if [[ $2 == $3 ]]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
E() { tools/lib/timeout.pl 120 "$X" exec -u root gpu "$@" </dev/null; }

[ -e "$LINOXS_HOME/envs/gpu" ] || "$X" create gpu --image debian:13 </dev/null || exit 1
"$X" start gpu </dev/null >/dev/null 2>&1
E sh -c 'command -v chromium && command -v python3 || { apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y mesa-vulkan-drivers chromium python3; }' >"$tmp/apt" 2>&1 || { tail -3 "$tmp/apt"; echo "FAIL  cannot install Chromium"; exit 1; }
"$X" exec -i -u root gpu sh -c 'cat > /tmp/browser.py' < tools/gpu/browser.py

# CPU seconds of the machine, its linoxs-gpu processes and the windows' program,
# a line for each process; used FILE: how much more now than in FILE. By process,
# as one that ends in between would take away all that it ever used.
under() { echo "$1"; for c in $(pgrep -P "$1"); do under "$c"; done; }
spent() { # shellcheck disable=SC2046
	ps -o pid=,time= -p "$(echo $(under "$vm") $(under "$gui") | tr ' ' ,)" | awk '{ split($2, t, "[:.]"); print $1, t[1] * 60 + t[2] + t[3] / 100 }'; }
used() { spent | awk 'NR == FNR { was[$1] = $2; next } { s += $2 - was[$1] } END { print s }' "$1" -; }
# Commands for linoxs-window, one answer a line in the program's output
tell() { echo "$*" >&8; }

# NAME WHAT FLAGS...: run Chromium, ask it, and leave NAME.json, NAME.WHAT.cpu, NAME.WHAT.png
run() {
	local n=$1 what=$2 port=$((9300 + RANDOM % 600)) gui w s t; shift 2
	mkfifo "$tmp/$n.fifo"
	LINOXS_WINDOW_TEST=$tmp/$n.fifo tools/lib/timeout.pl 90 "$X" gui gpu chromium --no-first-run --user-data-dir="/tmp/b.$n" \
		--window-size=1100,900 --remote-debugging-port=$port "$@" about:blank </dev/null >"$tmp/$n.out" 2>&1 & gui=$!
	exec 8<>"$tmp/$n.fifo"
	vm=$(pgrep -f "linoxs-vm .*$(cd "$LINOXS_HOME" && pwd -P)/envs/gpu/" | head -1)
	mkfifo "$tmp/$n.said"
	tools/lib/timeout.pl 80 "$X" exec gpu python3 /tmp/browser.py $port "$what" </dev/null >"$tmp/$n.json" 2>"$tmp/$n.said" &
	while read -r w s; do
		case "$w $s" in
		@*begin) spent >"$tmp/spent"; t=$(perl -MTime::HiRes=time -e 'print time'); sleep 2; tell shot 0 "$tmp/$n.${w#@}.png";;
		@*end) perl -MTime::HiRes=time -e 'printf "%.0f\n", 100 * $ARGV[0] / (time - $ARGV[1])' "$(used "$tmp/spent")" "$t" >"$tmp/$n.${w#@}.cpu";;
		*) echo "$w $s" >>"$tmp/$n.out";;
		esac
	done <"$tmp/$n.said"
	wait $gui; echo $? >"$tmp/$n.status"
	exec 8>&-
	E rm -rf "/tmp/b.$n"
}
get() { python3 -I -c 'import json, re, sys
j = json.load(open(sys.argv[1]))
if sys.argv[2] == "feature": print((re.findall(sys.argv[3] + r": *([^*\n]*)", j.get("gpu", "")) or [j.get("error")])[0])
else: print(j.get(sys.argv[2], j).get(sys.argv[3], j.get("error")))' "$tmp/$1.json" "$2" "$3" 2>&1 | tail -1; }
say() { echo "      $1: $(get "$2" "$3" fps | cut -c1-4) frames a second, 95% within $(get "$2" "$3" p95 | cut -c1-4) ms, CPU on the Mac $(cat "$tmp/$2.$3.cpu")%"; }

run gpu gpu,scroll,webgl
check "Chromium composites on the GPU" "$(get gpu feature Compositing)" "Hardware accelerated"
check "and draws its pages there" "$(get gpu feature Rasterization)" "Hardware accelerated*"
check "WebGL on the GPU, not read back" "$(get gpu feature WebGL)" "Hardware accelerated"
check "by the Mac's GPU" "$(get gpu webgl renderer)" "*Venus (Apple M*"
say "a page scrolls" gpu scroll
say "a WebGL scene" gpu webgl
# The scene's nearest ball fills the middle of the window's lower half: blue
sips -s format bmp "$tmp/gpu.webgl.png" --out "$tmp/w.bmp" >/dev/null 2>&1
check "the window shows it" "$(python3 -I -c 'import struct, sys
b = open(sys.argv[1], "rb").read()
at, w, h, bits = *struct.unpack_from("<I", b, 10), *struct.unpack_from("<ii", b, 18), struct.unpack_from("<H", b, 28)[0]
row = (w * bits // 8 + 3) // 4 * 4; y = abs(h) * 3 // 4
p = at + (y if h < 0 else h - 1 - y) * row + w // 2 * bits // 8
print("blue" if b[p] > 120 and b[p] > b[p + 2] * 1.5 else b[p:p + 3].hex())' "$tmp/w.bmp" 2>&1 | tail -1)" blue
check "it ends by itself" "$(cat "$tmp/gpu.status")" 0

LINOXS_GPU_DRIVER=/none run cpu gpu,scroll
check "Chromium without a GPU" "$(get cpu feature Compositing)" "Software only*"
say "a page scrolls" cpu scroll
# WebGL on the CPU, which Chromium does only when told to
LINOXS_GPU_DRIVER=/none run soft webgl --enable-unsafe-swiftshader --use-angle=swiftshader
check "WebGL without a GPU" "$(get soft webgl renderer)" "*SwiftShader*"
say "a WebGL scene" soft webgl
[ -n "${KEEP:-}" ] && cp -R "$tmp" "$KEEP"
[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }

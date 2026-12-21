#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Linux programs on the Mac's GPU (plan G.4).
#
#   tools/gpu/gpu-test.sh
#
# LINOXS_HOME (default build/m6/store2) has or gets an environment `gpu`
# (debian:13 with Mesa's drivers and a compiler; needs a network once). Needs
# `brew install mesa`. Shows no windows. Prints PASS/FAIL per check, then PASS
# or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2} LINOXS_WINDOW_TEST=/dev/null
X=$root/build/host/linoxs; fails=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-gpu.XXXXXX")
trap '"$X" stop gpu >/dev/null 2>&1; rm -r "$tmp"' EXIT
G() { local o=(); while [ "${1:0:1}" = - ]; do o+=("$1" "$2"); shift 2; done; tools/lib/timeout.pl 120 "$X" gui -u root ${o[@]+"${o[@]}"} gpu "$@" </dev/null 2>&1; }
check() { # NAME GOT WANT (a pattern)
	# shellcheck disable=SC2053
	if [[ $2 == $3 ]]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}

[ -e "$LINOXS_HOME/envs/gpu" ] || "$X" create gpu --image debian:13 </dev/null || exit 1
"$X" start gpu </dev/null >/dev/null 2>&1
tar cf - -C tools/gpu --no-xattrs draw.c draw.vert draw.frag trap.c in-linux.sh | "$X" exec -i gpu sh -c '
	mkdir -p /opt/draw && cd /opt/draw && tar xf - || exit 1
	{ command -v glslangValidator && command -v gcc && command -v vkcube && command -v es2gears_wayland; } >/dev/null || { apt-get update -qq; DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		gcc libc6-dev libvulkan-dev glslang-tools mesa-vulkan-drivers vulkan-tools mesa-utils; } >/dev/null 2>&1
	glslangValidator -V draw.vert -o draw.vert.spv >/dev/null && glslangValidator -V draw.frag -o draw.frag.spv >/dev/null &&
	gcc -O2 -w draw.c -o draw -lvulkan' || { echo "FAIL  cannot build draw.c"; exit 1; }

check "a Linux program names the Mac's GPU" "$(G /opt/draw/in-linux.sh name)" "*Venus (Apple M*"
out=$(G /opt/draw/in-linux.sh scenes); check "four scenes are drawn" "$(grep -c 'ms a frame' <<<"$out")" 8
"$X" exec gpu sh -c 'cd /opt/draw && tar cf - ?-*.ppm' </dev/null | tar xf - -C "$tmp"
check "as the CPU draws them" "$(python3 -I - "$tmp" <<'P'
import sys
for s in 'read', 'shade', 'tris', 'calls':
    a, b = (open(f'{sys.argv[1]}/{w}-{s}.ppm', 'rb').read() for w in 'gc')
    bad = sum(abs(x - y) > 2 for x, y in zip(a, b))
    print('same' if len(a) == len(b) and bad < len(a) / 200 else f'{s}: {bad} of {len(a)}', end=' ')
P
)" "same same same same "
out=$(G /opt/draw/in-linux.sh rough)
check "killed programs leave no memory behind" "$(grep -E 'lost|run' <<<"$out")" "lost: no"
check "six at once" "$(grep same <<<"$out")" "same: 5"
check "no more than half of the machine" "$(grep 'full after [1-9]' <<<"$out")" "*error -5"
check "and then it is free again" "$(grep 'after full' <<<"$out")" "after full: 0"

out=$(G /opt/draw/in-linux.sh own)
check "memory that only the GPU uses: a quarter of the Mac's" "$(tr '\n' ' ' <<<"$out")" "*no more memory for the GPU: it can have a quarter*after own: 0*"

# End linoxs-gpu in the middle: ours, found from the program that we start
tools/lib/timeout.pl 60 "$X" gui -u root gpu /opt/draw/in-linux.sh crash </dev/null >"$tmp/crash" 2>&1 & p=$!
under() { for c in $(pgrep -P "$1"); do [ "$(basename "$(ps -o comm= -p "$c")")" = linoxs-gpu ] && echo "$c"; under "$c"; done; }
for _ in $(seq 300); do grep -q READY "$tmp/crash" && break; sleep 0.1; done
g=$(under $p)
# What may it read? Asks macOS about that process (libsystem's sandbox_check)
check "linoxs-gpu is in a sandbox" "$(python3 -I - "${g:-0}" "$root/README.md" /System/Library/CoreServices/SystemVersion.plist <<'P'
import ctypes, sys
c = ctypes.CDLL(None).sandbox_check
c.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int]	# the path is a variable argument
for op, path in (b'file-read-data', sys.argv[2]), (b'file-read-data', sys.argv[3]), (b'file-write-data', sys.argv[2]):
    print('no' if c(int(sys.argv[1]), op, 1, ctypes.c_char_p(path.encode())) else 'yes', end=' ')
print('no' if c(int(sys.argv[1]), b'network-outbound', 0) else 'yes', 'no' if c(int(sys.argv[1]), b'process-exec', 0) else 'yes')
P
)" "no yes no no no"
[ -n "$g" ] && kill -9 $g
wait $p
check "linoxs-gpu dies: so does its program" "${g:+found }$(grep ended "$tmp/crash")" "found ended: 1"
check "and the next one draws" "$(grep next "$tmp/crash")" "next: 0"

out=$(G /opt/draw/in-linux.sh cube)
check "vkcube draws in a window" "$(tr '\n' ' ' <<<"$out")" "*Venus (Apple M*status 0*"
out=$(LINOXS_GPU_DRIVER=/none G /opt/draw/in-linux.sh cube)
check "and without the Mac's driver, with the CPU" "$(tr '\n' ' ' <<<"$out")" "*llvmpipe*status 0*"
out=$(G -e LINOXS_OPENGL=gpu /opt/draw/in-linux.sh gl)
check "OpenGL on the Mac's GPU, when asked for" "$(tr '\n' ' ' <<<"$out")" "*zink*Venus (Apple M*ended 1*"
check "OpenGL on the CPU otherwise" "$(G /opt/draw/in-linux.sh gl | grep -c llvmpipe)" 1
check "a forbidden system call says where it was (Chromium's sandbox)" "$(G /opt/draw/in-linux.sh trap)" "ok"
check "no linoxs-gpu is left" "$(under $$)" ""
[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }

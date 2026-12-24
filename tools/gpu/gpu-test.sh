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
trap '"$X" env stop gpu >/dev/null 2>&1; rm -r "$tmp"' EXIT
G() { local o=(); while [ "${1:0:1}" = - ]; do o+=("$1" "$2"); shift 2; done; tools/lib/timeout.pl 120 "$X" gui -u root ${o[@]+"${o[@]}"} gpu "$@" </dev/null 2>&1; }
check() { # NAME GOT WANT (a pattern)
	# shellcheck disable=SC2053
	if [[ $2 == $3 ]]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}

[ -e "$LINOXS_HOME/envs/gpu" ] || "$X" environment new gpu debian:13 </dev/null || exit 1
"$X" env start gpu </dev/null >/dev/null 2>&1
tar cf - -C tools/gpu --no-xattrs draw.c draw.vert draw.frag trap.c ints.c rows.c gl3.c in-linux.sh | "$X" env exec -i gpu sh -c '
	mkdir -p /opt/draw && cd /opt/draw && tar xf - || exit 1
	{ command -v glslangValidator && command -v gcc && command -v vkcube && command -v es2gears_wayland && ls /usr/include/GLES3/gl3.h /usr/include/GL/glcorearb.h; } >/dev/null || { apt-get update -qq; DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
		gcc libc6-dev libvulkan-dev glslang-tools mesa-vulkan-drivers vulkan-tools mesa-utils libgles-dev libegl-dev libgl-dev; } >/dev/null 2>&1
	glslangValidator -V draw.vert -o draw.vert.spv >/dev/null && glslangValidator -V draw.frag -o draw.frag.spv >/dev/null &&
	gcc -O2 -w ints.c -o ints -lEGL -lGLESv2 && gcc -O2 -w rows.c -o rows -lvulkan && gcc -O2 -w gl3.c -o gl3 -lEGL -lGL && gcc -O2 -w draw.c -o draw -lvulkan' || { echo "FAIL  cannot build draw.c"; exit 1; }

# Over SSH and with run, in a machine that has shown no window yet
for how in ssh run; do
	tools/lib/timeout.pl 60 "$X" env stop gpu >/dev/null 2>&1
	check "without a window first: $how" "$(tools/lib/timeout.pl 60 "$X" ${how/#run/env run} gpu sh -c 'vulkaninfo --summary 2>/dev/null | grep -m1 deviceName' </dev/null 2>&1 | tail -1)" "*Venus (Apple M*"
done
tools/lib/timeout.pl 60 "$X" env stop gpu >/dev/null 2>&1; "$X" env start gpu </dev/null >/dev/null 2>&1
check "a Linux program names the Mac's GPU" "$(G /opt/draw/in-linux.sh name)" "*Venus (Apple M*"
out=$(G /opt/draw/in-linux.sh scenes); check "four scenes are drawn" "$(grep -c 'ms a frame' <<<"$out")" 8
"$X" env exec gpu sh -c 'cd /opt/draw && tar cf - ?-*.ppm' </dev/null | tar xf - -C "$tmp"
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
check "nor any of the GPU's" "$(grep -c 'full after' <<<"$out") $(awk '/full after/{print $3}' <<<"$out" | sort -u | wc -l | tr -d ' ')" "2 1"
check "six at once" "$(grep same <<<"$out")" "same: 5"
check "no more than a quarter of the Mac" "$(grep 'full after [1-9]' <<<"$out" | tail -1)" "*error -*"
check "and then it is free again" "$(grep 'after full' <<<"$out")" "after full: 0"

out=$(G /opt/draw/in-linux.sh own)
check "memory that only the GPU uses: a quarter of the Mac's" "$(grep -c "no more memory for the GPU: it can have a quarter" "$LINOXS_HOME/envs/gpu/log") $(tr '\n' ' ' <<<"$out")" "[1-9]*after own: 0*"

# linoxs-gpu: the device, a child of our machine, and below it a process for
# each program, and one that waits for the next (the newest). End them in the
# middle, first the program's, then the one that waits, then the device.
vm() { pgrep -f "^$root/build/host/linoxs-vm .*$(cd "$LINOXS_HOME" && pwd -P)/envs/gpu/"; }
under() { for c in $(pgrep -P "$1"); do ps -o command= -p "$c" | grep -q "/linoxs-gpu --$2 " && echo "$c"; under "$c" "$2"; done; }
crash() { # RENDERER-OR-DEVICE: leaves $g, its process, and $tmp/crash
	tools/lib/timeout.pl 60 "$X" gui -u root gpu /opt/draw/in-linux.sh crash </dev/null >"$tmp/crash" 2>&1 & p=$!
	for _ in $(seq 300); do grep -q READY "$tmp/crash" && break; sleep 0.1; done
	g=$(under "$(vm)" "$1" | sed -n 1p); d=$(under "$(vm)" device | sed -n 1p)
}
crash renderer
for w in "$g" "$d"; do
# What may it read? Asks macOS about that process (libsystem's sandbox_check)
check "$([ "$w" = "$g" ] && echo "the driver's process" || echo "the device") is in a sandbox" "$(python3 -I - "${w:-0}" "$root/README.md" /System/Library/CoreServices/SystemVersion.plist <<'P'
import ctypes, sys
c = ctypes.CDLL(None).sandbox_check
c.argtypes = [ctypes.c_int, ctypes.c_char_p, ctypes.c_int]	# the path is a variable argument
for op, path in (b'file-read-data', sys.argv[2]), (b'file-read-data', sys.argv[3]), (b'file-write-data', sys.argv[2]):
    print('no' if c(int(sys.argv[1]), op, 1, ctypes.c_char_p(path.encode())) else 'yes', end=' ')
print('no' if c(int(sys.argv[1]), b'network-outbound', 0) else 'yes', 'no' if c(int(sys.argv[1]), b'process-exec', 0) else 'yes')
P
)" "$([ "$w" = "$g" ] && echo no yes no no no || echo no no no no no)"
done
[ -n "$g" ] && kill -9 "$g"
wait $p
check "the driver's process dies: so does its program" "${g:+found }$(grep ended "$tmp/crash")" "found ended: 1"
check "and the next one draws" "$(grep next "$tmp/crash")" "next: 0"
out=$(G sh -c 'sleep 1; echo up' &  sleep 0.5; w=$(under "$(vm)" renderer | tail -1); [ -n "$w" ] && kill -9 "$w" && echo killed; wait)
check "one that waits dies: the next program draws all the same" "$(tr '\n' ' ' <<<"$out")$(G /opt/draw/in-linux.sh name)" "*killed*Venus (Apple M*"
crash device; kill -9 "$d"; wait $p
check "the device dies: so does its program" "$(grep ended "$tmp/crash")" "ended: 1"
check "and the next one has a new device" "$(G /opt/draw/in-linux.sh name)" "*Venus (Apple M*"

out=$(G /opt/draw/in-linux.sh cube)
check "vkcube draws in a window" "$(tr '\n' ' ' <<<"$out")" "*Venus (Apple M*status 0*"
out=$(LINOXS_GPU_DRIVER=/none G /opt/draw/in-linux.sh cube)
check "and without the Mac's driver, with the CPU" "$(tr '\n' ' ' <<<"$out")" "*llvmpipe*status 0*"
out=$(G -e LINOXS_OPENGL=gpu /opt/draw/in-linux.sh gl)
check "OpenGL on the Mac's GPU, when asked for" "$(tr '\n' ' ' <<<"$out")" "*zink*Venus (Apple M*ended 1*"
out=$(G -e LINOXS_OPENGL=gpu -e MESA_GL_VERSION_OVERRIDE=3.3 -e MESA_GLES_VERSION_OVERRIDE=3.0 /opt/draw/ints)
check "textures of integers, eight kinds, filled in four ways" "$(grep -o ' [a-z]* 77' <<<"$out" | wc -l | tr -d ' ') $(grep -c "zink" <<<"$out")" "32 1"
check "the rows of pictures that programs hand on" "$(G /opt/draw/rows | tail -1)" "rows of 1280, rows of 1280, refused"
# Only with a Mac driver that has transform feedback (Mesa 27, or our own build)
# (llvmpipe, listed after the Mac's GPU, has it, so look at that one's block only)
if "$X" env run gpu sh -c 'vulkaninfo 2>/dev/null | awk "/deviceName/ { v = /Venus/ } v && /transformFeedback *= true/ { f = 1 } END { exit !f }"' </dev/null; then
	out=$(G -e LINOXS_OPENGL=gpu -e LIBGL_ALWAYS_SOFTWARE=0 -e MESA_LOADER_DRIVER_OVERRIDE=zink /opt/draw/gl3 2>/dev/null)
	check "OpenGL 3.3 on the Mac's GPU, without being told to say so" "$(grep -c 'zink.*3\.3' <<<"$out") $(grep -c ' ok$' <<<"$out")" "1 6"
else
	echo "SKIP  OpenGL 3.3: this Mac driver has no transform feedback"
fi
check "OpenGL on the CPU otherwise" "$(G /opt/draw/in-linux.sh gl | grep -c llvmpipe)" 1
check "a forbidden system call says where it was (Chromium's sandbox)" "$(G /opt/draw/in-linux.sh trap)" "ok"
d=$(under "$(vm)" device; under "$(vm)" renderer)
"$X" env stop gpu >/dev/null 2>&1; sleep 0.5
check "no linoxs-gpu is left" "$(wc -w <<<"$d" | tr -d ' ') $(for i in $d; do ps -o command= -p "$i"; done)" "[1-9] "
[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }

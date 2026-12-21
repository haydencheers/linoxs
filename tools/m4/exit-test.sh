#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# M4 exit test: `linoxs run` with single binaries.
#
#   tools/m4/exit-test.sh          build what is missing, run every check
#   ROOT=DIR tools/m4/...          Linux root for the dynamic-binary check
#                                  (default /Volumes/linoxs-cs/roots/debian13)
#
# Checks: exit codes, argv, stdout/stderr apart, stdin from a pipe,
# SIGPIPE, host SIGINT, a read-write volume, a dynamically linked program
# with --root, the static Go HTTP server (self-test over loopback), the
# Ethernet datapath (tools/m4/netpeer), and outbound TCP through the NAT
# (linoxs-net) and a published port when it is built. Prints PASS/FAIL per check, then PASS or
# FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
L=build/host/linoxs
B=build/m4/bin
LROOT=${ROOT:-/Volumes/linoxs-cs/roots/debian13}
tools/source-disk.sh "$LROOT"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-m4.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fails=0

make -s -C host >/dev/null || exit 1
[ -f build/guest/initramfs.cpio ] || tools/guest/build.sh >/dev/null
[ -x $B/goserver ] && [ -x $B/hello ] || { tools/m4/build-tests.sh >/dev/null; }
[ -x build/m4/netpeer ] || clang -O2 -o build/m4/netpeer tools/m4/netpeer.c

run() { tools/lib/timeout.pl 60 "$L" run "$@"; }
check() {	# check NAME CONDITION-RESULT(0 = pass) DETAIL
	if [ "$2" = 0 ]; then echo "PASS  $1"; else echo "FAIL  $1: $3"; fails=$((fails + 1)); fi
}

run --no-net $B/hello fail "a b" </dev/null >"$tmp/out" 2>"$tmp/err"; st=$?
grep -q '^hello from Linux: argc=3 \[fail\] \[a b\]$' "$tmp/out" && grep -q 'stderr' "$tmp/err" && ! grep -q stderr "$tmp/out"
check "static program: exit code 3, argv, stdout and stderr apart" $(( st != 3 || $? != 0 )) "status $st"

n=$(head -c 1000000 /dev/urandom | run --no-net $B/busybox wc -c 2>&1 | tr -d ' ')
check "1 MB on stdin through a pipe" $(( n != 1000000 )) "wc says $n"

(run --no-net $B/busybox yes </dev/null 2>/dev/null; echo $? >"$tmp/st") | head -1 >/dev/null
sleep 1; st=$(cat "$tmp/st")
check "SIGPIPE ends the program: status 141" $(( st != 141 )) "status $st"

"$L" run --no-net $B/busybox sleep 30 </dev/null >/dev/null 2>&1 & p=$!	# linoxs itself, not a subshell
sleep 1.5; kill -INT $p; wait $p; st=$?
check "host SIGINT reaches the program: status 130" $(( st != 130 )) "status $st"

mkdir "$tmp/vol"; echo from-mac >"$tmp/vol/in"
run --no-net -v "$tmp/vol:/data" $B/busybox sh -c 'cat /data/in > /data/out; echo from-linux >> /data/out' </dev/null
check "read-write volume" $(( $(cat "$tmp/vol/out" 2>/dev/null | tr '\n' ' ' | grep -c 'from-mac from-linux') != 1 )) "$(cat "$tmp/vol/out" 2>&1)"

if [ -d "$LROOT/usr/lib" ]; then
	run --no-net --root "$LROOT" $B/hello-dyn fail </dev/null >"$tmp/out" 2>/dev/null; st=$?
	check "dynamically linked program with --root $LROOT" $(( st != 3 )) "status $st, $(head -1 "$tmp/out")"
else
	check "dynamically linked program" 1 "no Linux root at $LROOT (set ROOT)"
fi

# image config (ROOT/.linoxs, tools/m5/image-config.sh): env, workdir, user, cmd
r=$tmp/root; mkdir -p "$r/bin" "$r/etc" "$r/srv/app" "$r/.linoxs"
cp $B/busybox "$r/bin/busybox"; ln -s busybox "$r/bin/sh"
echo 'app:x:77:78:app:/srv/app:/bin/sh' >"$r/etc/passwd"
echo 'CFG=image' >"$r/.linoxs/env"; echo /srv/app >"$r/.linoxs/workdir"; echo app >"$r/.linoxs/user"
printf 'sh\0-c\0busybox id -u; pwd; echo "$CFG $HOME" >/dev/stdout\0' >"$r/.linoxs/cmd"
got=$(run --no-net --root "$r" </dev/null 2>&1 | tr '\n' ' ')
check "image environment, workdir, user and command" $([ "$got" = "77 /srv/app image /srv/app " ]; echo $?) "got '$got'"
printf 'busybox\0echo\0entry\0' >"$r/.linoxs/entrypoint"
got="$(run --no-net --root "$r" a b </dev/null 2>&1)|$(run --no-net --root "$r" --entrypoint '' -u 0 -w / -e CFG=mine sh -c 'busybox id -u; pwd; echo $CFG $HOME' </dev/null 2>&1 | tr '\n' ' ')"
check "entrypoint with arguments; --entrypoint, -u, -w, -e override" $([ "$got" = "entry a b|0 / mine /root " ]; echo $?) "got '$got'"

got=$(run --no-net $B/busybox sh -c 'busybox grep -c "^none /sys/fs/cgroup cgroup2" /proc/mounts; busybox unshare -U -r busybox id -u' </dev/null 2>&1 | tr '\n' ' ')
check "cgroup v2 mounted; user namespaces" $([ "$got" = "1 0 " ]; echo $?) "got '$got'"

run --no-net $B/goserver -selftest </dev/null >"$tmp/out" 2>&1; st=$?
check "static Go HTTP server: $(tail -1 "$tmp/out")" $st "$(cat "$tmp/out")"

(export LINOXS_NET_HELPER=build/m4/netpeer; run $B/busybox ping -c 3 -W 2 10.0.2.2 </dev/null >"$tmp/out" 2>&1); st=$?
check "Ethernet datapath: ping the test peer" $st "$(grep packets "$tmp/out")"

if [ -x build/host/linoxs-net ]; then
	run $B/busybox wget -q -O - http://example.com/ </dev/null >"$tmp/out" 2>&1; st=$?
	check "outbound TCP through the NAT (wget example.com)" $(( st != 0 || $(grep -c -i '<html' "$tmp/out") == 0 )) "status $st"
	# -p: a guest server on 8080 is reachable at 127.0.0.1:$port on the Mac
	port=$((37000 + $$ % 2900))
	echo published >"$tmp/index.html"
	tools/lib/timeout.pl 20 "$L" run -v "$tmp:/www" -p $port:8080 $B/busybox httpd -f -p 8080 -h /www </dev/null >/dev/null 2>&1 &
	hp=$!
	got=
	for i in 1 2 3 4 5 6 7 8 9 10; do
		got=$(curl -s -m 2 http://127.0.0.1:$port/index.html) && [ "$got" = published ] && break
		sleep 0.5
	done
	kill -TERM $hp 2>/dev/null; wait $hp 2>/dev/null
	check "published port (-p $port:8080 to busybox httpd)" $([ "$got" = published ]; echo $?) "got '$got'"
else
	check "outbound TCP through the NAT" 1 "build/host/linoxs-net not built (brew install libslirp)"
fi

if [ $fails = 0 ]; then echo PASS; else echo "FAIL ($fails)"; exit 1; fi

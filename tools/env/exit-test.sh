#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Environments test (plan E.2 and E.3, decision 0008).
#
#   tools/env/exit-test.sh
#
# Offline, except that the first check installs a package from Debian's
# mirror. Needs debian:13 in the store LINOXS_HOME (default: the M6 test
# store), and makes its environments there, named t-PID-*; it removes them.
# Prints PASS/FAIL per check, then PASS or FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
B="$root/build/host/linoxs"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-env.XXXXXX")
E=t-$$-a
F=t-$$-b
port=$((32000 + $$ % 1900))
fails=0
L() { tools/lib/timeout.pl 90 "$B" "$@"; }
cleanup() {
	for e in $E $F $E-usr; do
		[ -d "$LINOXS_HOME/envs/$e" ] || continue
		L env stop $e 2>/dev/null; L env rm $e 2>/dev/null
	done
}
trap cleanup EXIT
check() {	# check NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
fsck() {	# is the stopped environment's disk consistent as it lies?
	L run --no-net --no-cwd --root build/guest/unpack-root --disk "$LINOXS_HOME/envs/$1/disk.ext4" \
		e2fsck -fn /dev/ubda </dev/null >"$tmp/fsck" 2>&1
	echo $?
}
wait_for() { for _ in $(seq 100); do "$@" >/dev/null 2>&1 && return 0; sleep 0.1; done; return 1; }

L environment new $E debian:13 -p 127.0.0.1:$port:8000 -e SAVED=yes -v "$tmp:/mac" </dev/null 2>"$tmp/err"
check "create" "$? $(tail -1 "$tmp/err")" "0 linoxs: created environment $E from debian:13"
id=$(head -1 "$LINOXS_HOME/refs/docker.io%2Flibrary%2Fdebian:13" | cut -c8-)
check "a prepared disk is kept with the image, for the next" "$(stat -f %Lp "$LINOXS_HOME/images/$id/writable-1.ext4")" 444
L environment new $E debian:13 </dev/null 2>"$tmp/err"
check "a name is used once" "$? $(cat "$tmp/err")" "125 linoxs: $E already exists"

# E.2
L env run $E sh -c 'apt-get update -qq && apt-get install -y -qq --no-install-recommends perl-doc figlet python3 sudo' </dev/null >"$tmp/apt" 2>&1
check "install packages" "$?" 0
check "the disk is clean after a normal exit" "$(fsck $E)" 0
check "they are there in the next run" "$(L env run $E figlet -f term hello </dev/null 2>&1)" "hello"
check "create's options are kept; run's come after" \
	"$(L env run -e SAVED=no -e X=1 $E sh -c 'echo $SAVED $X $(hostname); ls /mac | head -1' </dev/null 2>&1 | tr '\n' ' ')" "no 1 $E apt "
check "exit status" "$(L env run $E sh -c 'exit 42' </dev/null; echo $?) $(L env run $E sh -c 'kill -9 $$' </dev/null; echo $?) $(L env run $E nosuch </dev/null 2>/dev/null; echo $?)" "42 137 127"
check "stdin, stdout and stderr are separate pipes" "$(printf 'one\ntwo\n' | L env run $E sh -c 'cat; echo err >&2' 2>"$tmp/e2") $(cat "$tmp/e2")" "one
two err"

# Links of programs without a window open on the Mac
printf '#!/bin/sh\necho "$1" >>%s/links\n' "$tmp" >"$tmp/opener"; chmod +x "$tmp/opener"
K() { LINOXS_OPEN="$tmp/opener" L env run "$@" </dev/null 2>&1; }
K $E python3 -c 'import webbrowser; print(webbrowser.open("https://example.org/a?b=1&c=%20d"))' >/dev/null
K -u nobody $E sh -c '"$BROWSER" mailto:a@example.org file:///etc/passwd /Applications/Calculator.app "http://x y" -a'
wait_for sh -c "[ \$(wc -l <$tmp/links) -ge 2 ]"
check "a link opens on the Mac, and nothing else does" "$(sort "$tmp/links" | xargs)" "https://example.org/a?b=1&c=%20d mailto:a@example.org"
: >"$tmp/links"
K $E sh -c 'for i in 1 2 3 4 5 6 7 8; do $BROWSER http://localhost/$i; done' >/dev/null
wait_for sh -c "[ \$(wc -l <$tmp/links) -ge 5 ]"
sleep 0.5	# for one too many
check "no more than 5 links in 10 seconds" "$(wc -l <"$tmp/links" | tr -d ' ')" 5
check "a \$BROWSER of one's own stays" "$(K -e BROWSER=w3m $E sh -c 'echo $BROWSER')" w3m

# An ordinary user for programs with windows, called and numbered as on the Mac
me=$(sed 's/:.*//' "$LINOXS_HOME/envs/$E/person")
check "the ordinary user is the Mac's" "$(cat "$LINOXS_HOME/envs/$E/person")" "$(id -un | tr 'A-Z' 'a-z' | tr -cd 'a-z0-9_-'):$(id -u)"
G() { LINOXS_WINDOW_TEST=/dev/null L gui "$@" </dev/null 2>&1; }
(for i in 1 2 3 4; do G $E sh -c 'id -un >&2' & done; wait) >"$tmp/me"
check "gui runs as them, made once by four at a time" \
	"$(sort "$tmp/me" | uniq -c | tr -s ' ') $(L env run $E grep -c "^$me:" /etc/passwd </dev/null)" " 4 $me 1"
check "at home, with the files of a new one" "$(G $E sh -c 'echo $(pwd) $(stat -c %u .bashrc) >&2')" "/home/$me $(id -u)"
check "shared folders are theirs on both sides" \
	"$(G $E sh -c 'echo hi >/mac/mine; stat -c %U /mac/mine >&2') $(cat "$tmp/mine") $(stat -f %u "$tmp/mine")" "$me hi $(id -u)"
check "sudo asks for no password" "$(G $E sh -c 'sudo -n id -un >&2')" root
check "it knows its own name" "$(L env run $E sh -c 'getent hosts $(hostname)' </dev/null | tr -s ' ')" "10.0.2.15 $E"
check "the user database is in order" "$(L env run $E sh -c "pwck -r | grep -c $me; grpck -r; echo \$?" </dev/null 2>&1 | tr '\n' ' ')" "0 0 "
check "run and shell are root's as before; -u chooses" \
	"$(L env run $E id -un </dev/null) $(L env run -u $me $E id -un </dev/null) $(G -u nobody $E sh -c 'id -un >&2')" "root $me nobody"
# owner, 21 Dec 2026: the image's user, unless the command line names one
L environment new $E-usr memcached:latest >/dev/null 2>&1
check "run and shell are the image's user (memcached: memcache); -u chooses" \
	"$(L env run $E-usr id -un </dev/null) $(echo 'id -un' | L shell $E-usr 2>/dev/null | tail -1) $(L env run -u root $E-usr id -un </dev/null) $(echo 'id -un' | L shell -u root $E-usr 2>/dev/null | tail -1)" \
	"memcache memcache root root"
L env stop $E-usr >/dev/null 2>&1; L env rm $E-usr >/dev/null 2>&1
head -c 30000000 /dev/urandom >"$tmp/big"
check "30 MB through, unchanged" "$(L env run $E cat <"$tmp/big" | shasum | cut -c1-40)" "$(shasum <"$tmp/big" | cut -c1-40)"

L env run $E sh -c 'echo before >/root/kept; sync; echo ready; while :; do date >>/root/junk; mkdir -p /root/d/$RANDOM; done' </dev/null >"$tmp/out" 2>&1 &
run=$!
wait_for grep -q ready "$tmp/out"
vm=$(ps -axo pid=,command= | awk -v d="envs/$E/disk.ext4" '/linoxs-vm/ && index($0, d) && !/awk/ {print $1}')
kill -9 $vm
wait $run
check "a killed VM is reported" "$? $(grep -c 'ended unexpectedly' "$tmp/out")" "125 1"
check "and its disk recovers" "$(L env run $E cat /root/kept </dev/null) $(fsck $E)" "before 0"

# E.3
L env run $E sh -c 'echo up; exec sleep 31.7' </dev/null >"$tmp/a" 2>&1 & a=$!
wait_for grep -q up "$tmp/a"
check "a second program joins and sees the first" "$(L env run $E sh -c 'cat /proc/[0-9]*/cmdline | tr "\0" " " | grep -o "[s]leep 31.7"' </dev/null)" "sleep 31.7"
check "ls shows it running" "$(L ls | awk -v e=$E '$1==e{print $2, $3, $4, $5}')" "debian:13 running, 1 program"
L env run -m 1G $E true </dev/null 2>"$tmp/err"
check "options that need a start are refused" "$? $(grep -c 'already running' "$tmp/err")" "125 1"
L env rm $E 2>"$tmp/err"
check "a running environment is not removed" "$? $(grep -c 'is running' "$tmp/err")" "1 1"
pkill -INT -P $a 2>/dev/null || kill -INT $a
wait $a
check "a signal reaches the program" "$?" 130
wait_for sh -c "! '$B' ls | grep '^$E .*running'"
check "it stops after the last program" "$(L ls | awk -v e=$E '$1==e{print $3}')" "stopped"

python3 -I - "$B" $E >"$tmp/pty" 2>&1 <<'EOF'
import os, pty, select, struct, fcntl, sys, termios, time
def term(rows, cols, *cmd):
    pid, fd = pty.fork()
    if pid == 0:
        time.sleep(0.3)
        os.execv(sys.argv[1], [sys.argv[1], *cmd])
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
    return pid, fd
def until(fd, want, t=30):
    got, end = b"", time.time() + t
    while want not in got and time.time() < end:
        if select.select([fd], [], [], 0.2)[0]:
            try: got += os.read(fd, 65536)
            except OSError: break
    if want not in got: print("missing", want, "in", got[-300:]); sys.exit(1)
    return got
def status(pid, fd):	# read to the end: a client flushes its terminal as it leaves
    while True:
        try:
            if not os.read(fd, 65536): break
        except OSError: break
    return os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])
p1, t1 = term(33, 101, "shell", sys.argv[2])
until(t1, b"# "); os.write(t1, b"stty size; tty; echo one-$((1+1))\n"); g = until(t1, b"one-2")
assert b"33 101" in g, g
p2, t2 = term(24, 80, "shell", sys.argv[2])
until(t2, b"# "); os.write(t2, b"stty size; tty; echo two-$((1+1)); ps ax 2>/dev/null; ls /dev/pts\n"); g2 = until(t2, b"two-2")
assert b"24 80" in g2 and b"/dev/pts/1" in g2, g2
fcntl.ioctl(t1, termios.TIOCSWINSZ, struct.pack("HHHH", 50, 120, 0, 0)); os.kill(p1, 28)
time.sleep(0.3); os.write(t1, b"stty size; echo three-$((1+2))\n"); assert b"50 120" in until(t1, b"three-3")
os.write(t1, b"sleep 1000\n"); time.sleep(0.5); os.write(t1, b"\x03"); time.sleep(0.2)
os.write(t1, b"echo st-$?\n"); until(t1, b"st-130")
os.write(t1, b"exit 7\n"); print(status(p1, t1))
os.write(t2, b"echo still-$((2+2))\n"); until(t2, b"still-4")
os.write(t2, b"exit\n"); print(status(p2, t2))
EOF
check "two terminals: sizes, resize, ^C, job end, status" "$(tr '\n' ' ' <"$tmp/pty")" "7 0 "

L env start $E </dev/null; st=$?
L env run $E sh -c 'mkdir -p /srv/w; echo served >/srv/w/i; cd /srv/w; setsid python3 -m http.server 8000 >/dev/null 2>&1 </dev/null &' </dev/null
wait_for curl -sf -m 2 "http://127.0.0.1:$port/i"
check "^C at any early moment" "$(tools/lib/timeout.pl 200 python3 -I tools/env/interrupt.py "$B" $E 400)" "0 lost"
check "start: a server keeps running and is reachable" "$st $(curl -sf -m 5 "http://127.0.0.1:$port/i") $(L ls | awk -v e=$E '$1==e{print $3, $4}')" "0 served running, 0"
L env stop $E; st=$?
check "stop, and the disk is clean" "$st $(fsck $E)" "0 0"

for i in 1 2 3 4 5 6 7 8; do L env run $E sh -c "echo $i >>/root/all" </dev/null & done >"$tmp/par" 2>&1
wait
check "eight at once, from stopped" "$(L env run $E sort /root/all </dev/null | tr -d '\n') $(cat "$tmp/par")" "12345678 "

L environment new $F debian:13 --size 40G </dev/null 2>/dev/null
check "environments are separate; --size" "$(L env run --no-net $F sh -c 'ls /root/kept 2>/dev/null; df -BG / | awk "END{print (\$2+0 > 36)}"' </dev/null)" "1"
L env rm $E $F 2>/dev/null
check "rm" "$? $(ls "$LINOXS_HOME/envs" | grep -c "t-$$")" "0 0"

if [ $fails = 0 ]; then echo PASS; else echo "FAIL ($fails)"; exit 1; fi

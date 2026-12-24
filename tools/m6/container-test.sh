#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Docker's words for containers (decision 0012): the same command lines, run
# by real docker (docker:dind, inside linoxs) and by linoxs, must print the
# same and exit alike; then what only linoxs has. LINOXS_HOME needs alpine:3,
# debian:13, docker:dind and nginx:latest; docker pulls alpine:3 itself.
# --ours: without docker. Prints PASS/FAIL per check, then PASS or FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export X=$root/build/host/linoxs
S=${LINOXS_HOME:-$root/build/m6/store2}
tmp=$(mktemp -d); bad=0
# A store of its own, with the same images: ps and prune must see no others
export LINOXS_HOME=$tmp/h; mkdir -p "$LINOXS_HOME"
for d in images blobs refs; do ln -s "$S/$d" "$LINOXS_HOME/$d"; done; mkdir "$LINOXS_HOME/tmp"
L() { tools/lib/timeout.pl 60 "$X" "$@"; }
trap 'for e in $(ls "$LINOXS_HOME/envs" 2>/dev/null); do "$X" rm -f "$e" || "$X" env rm -f "$e"; done >/dev/null 2>&1; rm -r "$tmp"' EXIT
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; bad=1; fi; }
wait_for() { for _ in $(seq 100); do "$@" >/dev/null 2>&1 && return; sleep 0.1; done; echo "      waited in vain: $*"; }

if [ "${1:-}" != --ours ]; then
	cat >"$tmp/in-guest.sh" <<-'G'
		mkdir -p /var/lib/docker && mount -t tmpfs none /var/lib/docker
		dockerd >/tmp/d.log 2>&1 &
		i=0; until docker version >/dev/null 2>&1 || [ $i = 240 ]; do i=$((i+1)); sleep 0.25; done
		docker pull -q alpine:3 >/dev/null || tail -5 /tmp/d.log >&2
		T=/tmp D=docker sh /t/container-cases.sh
	G
	LINOXS_HOME=$S tools/lib/timeout.pl 400 "$X" run -m 3G -v "$root/tools/m6:/t:ro" -v "$tmp:/g:ro" --entrypoint sh docker:dind \
		/g/in-guest.sh </dev/null >"$tmp/docker" 2>"$tmp/docker.err" & dk=$!
	T=$tmp D=$X tools/lib/timeout.pl 400 sh tools/m6/container-cases.sh </dev/null 2>"$tmp/linoxs.err" | sed "s|$X|docker|g" >"$tmp/linoxs"
	wait $dk
	# One "CASE | output | status" per line
	for w in docker linoxs; do awk '/^== /{if(l!="")print l; l=$0; next} {l=l " | " $0} END{print l}' "$tmp/$w" |
		sed "s/ $(printf '\r')//; s/$(printf '\r')//g; s/ | OCI runtime exec failed[^|]*/ /; s/  *|/ |/g" >"$tmp/$w.l"; done
	n=$(wc -l <"$tmp/docker.l" | tr -d ' ')
	check "docker ran all cases" "$([ "$n" -gt 90 ] && echo yes || { tail -5 "$tmp/docker.err"; echo "$n"; })" yes
	if diff "$tmp/docker.l" "$tmp/linoxs.l" >"$tmp/diff"; then echo "PASS  $n command lines: the same output and status as docker"; else
		echo "FAIL  differences (<: docker, >: linoxs)"; cut -c1-300 "$tmp/diff"; bad=1; fi
fi

# --- only linoxs
E=env-$$
L environment new $E debian:13 2>/dev/null
L env run $E sh -c 'echo mine >/root/f' </dev/null
L run -d --name con alpine:3 sleep 300 >/dev/null
check "ps -a shows no environment, ls no container" "$(L ps -a --format '{{.Names}}') $(L ls | awk 'NR>1{print $1}' | sort | xargs)" "con $E"
L rm -f $(L ps -aq) >/dev/null; L container prune -f >/dev/null
check "rm -f \$(ps -aq) and prune leave it alone" "$(L env run $E cat /root/f </dev/null)" mine
check "-d with an environment's name is refused" "$(L run -d $E 2>&1 | grep -c 'is an environment')" 1
L env start $E; check "start and stop of an environment as before" "$(L ls | awk '/running/{print $1}') $(L env stop $E 2>&1) $(L ls | grep -c running)" "$E $E 0"

L run -d --name alpine alpine:3 sleep 300 >/dev/null
check "run IMAGE is the image, also if a container is called so" "$(L run --rm alpine:3 echo a </dev/null) $(L ps --format '{{.Names}}')" "a alpine"
check "shell-less exec in it" "$(L exec alpine echo b)" b
check "a throwaway run leaves nothing" "$(L run alpine:3 true </dev/null; L ps -aq | wc -l | tr -d ' ')" 1
L rm -f alpine >/dev/null

# export: owners, rights, links; an environment; nothing half
L run --name exo alpine:3 sh -c 'echo a >/new; ln /new /z; ln -s new /soft; chown 12:34 /new; chmod 4750 /new' >/dev/null
L export exo | python3 -I -c '
import sys, tarfile
t = {m.name: m for m in tarfile.open(fileobj=sys.stdin.buffer, mode="r|")}
n = t["new"]; print(n.uid, n.gid, oct(n.mode), t["z"].linkname, t["soft"].linkname, sorted(t)[0] != "", any(k.startswith(("/", "proc/", "sys/")) for k in t))' >"$tmp/exo"
check "export: owners, rights and links" "$(cat "$tmp/exo")" "12 34 0o4750 new new True False"
check "export of an environment" "$(L env export $E | tar xOf - root/f)" mine
L export -o "$tmp/none.tar" nosuch 2>/dev/null; check "export that fails leaves no file" "$? $(ls "$tmp" | grep -c none)" "1 0"
L rm exo >/dev/null

# cp, what docker cannot or does not do
L run -d --name cpc -v "$tmp/shared:/shared" alpine:3 sh -c 'mkdir /q; echo "host only" >/q/a; exec sleep 300' >/dev/null
echo env >"$tmp/ef"; L env cp "$tmp/ef" $E:/root/; L env cp $E:/root/ef "$tmp/ef2"
check "cp to and from an environment that is stopped" "$(cat "$tmp/ef2") $(L env run $E cat /root/f </dev/null)" "env mine"
L cp "$tmp/ef" cpc:/shared/; check "cp into a shared folder" "$(cat "$tmp/shared/ef")" env
xattr -w com.example.note x "$tmp/ef"; L cp "$tmp/ef" cpc:/q/; check "no ._ files of the Mac's" "$(L exec cpc ls -A /q | xargs)" "a ef"
L exec cpc sh -c 'echo x >/q/s; chmod 4755 /q/s'; L cp cpc:/q/s "$tmp/s"
check "setuid does not come to the Mac" "$(stat -f %Lp "$tmp/s") $(stat -f %Su "$tmp/s")" "755 $(id -un)"
printf 'a\n' >"$tmp/Grüße ☃"; L cp "$tmp/Grüße ☃" cpc:/q/; check "names beyond ASCII, both ways" \
	"$(L exec cpc ls /q | grep -c 'Grüße ☃') $(L cp "cpc:/q/Grüße ☃" "$tmp/u" && cat "$tmp/u")" "1 a"
mkfile -n 300m "$tmp/big"; head -c 1000 /dev/urandom >>"$tmp/big"; L cp "$tmp/big" cpc:/q/; L cp cpc:/q/big "$tmp/big2"
check "300 MB, mostly a hole, both ways" "$(cmp "$tmp/big" "$tmp/big2" && echo same)" same
L exec cpc sh -c 'cd /q; mkdir -p t/u; head -c 100 /dev/zero | tr "\0" z >t/u/z; ln t/u/z t/hard; i=0; while [ $i -lt 300 ]; do echo $i >t/$i; i=$((i+1)); done'
L cp cpc:/q/t "$tmp/t"; L cp "$tmp/t" cpc:/q/t2; check "300 files there and back" "$(L exec cpc sh -c 'diff -r /q/t /q/t2 && echo same')" same
check "hard links stay so" "$(stat -f %l "$tmp/t/hard") $(L exec cpc stat -c %h /q/t2/hard)" "2 2"
L cp cpc:/q - | L env cp - $E:/srv; check "from one to another through a pipe" "$(L env run $E cat /srv/q/a </dev/null)" "host only"
check "all of /, but not what the kernel makes up" "$(L cp cpc:/ - | tar -tf - | grep -cE '^\./(proc|sys)/.')" 0
L stop -t 0 cpc >/dev/null; (L cp "$tmp/big" cpc:/q/big3 & L start cpc >/dev/null; wait)
check "start while cp has it: waits, then runs as it should" "$(L ps --format '{{.Names}} {{.State}}') $(L exec cpc stat -c %s /q/big3)" "cpc running 314573800"
(cd "$tmp" && tar -cf - big) | L cp - cpc:/srv
check "a tar of the Mac's with a file with holes" "$(L exec cpc md5sum /srv/big | cut -c1-32)" "$(md5 -q "$tmp/big")"
L rm -f cpc >/dev/null

# inspect of what docker has not
check "inspect an environment" "$(L env inspect -f '{{.Name}} {{.State.Status}} {{.Config.Image}}' $E)" "/$E exited debian:13"
check "its output is JSON" "$(L env inspect $E alpine:3 | python3 -c 'import json,sys; print(len(json.load(sys.stdin)))')" 2
check "asking for what is not known is an error" "$(L env inspect -f '{{.HostConfig.CgroupParent}}' $E 2>&1 | tail -1)" "linoxs: --format: there is no CgroupParent"

# --rm, whatever happens
vm() { ps -axo pid=,command= | awk -v d="envs/$1/disk.ext4" '/linoxs-vm/ && index($0, d) && !/awk/ {print $1}'; }
keeper() { ps -axo pid=,ppid= | awk -v v="$(vm "$1")" '$1==v{print $2}'; }
L run -d --rm --name x1 alpine:3 sleep 300 >/dev/null; kill -9 $(vm x1)
wait_for sh -c "! ls $LINOXS_HOME/envs/x1"
check "--rm: gone after its VM is killed" "$(ls "$LINOXS_HOME/envs" | xargs)" "$E"
L run -d --rm --name x2 alpine:3 sleep 300 >/dev/null; L run -d --name x3 alpine:3 sleep 300 >/dev/null
kill -9 $(keeper x2) $(keeper x3); wait_for sh -c "[ -z \"\$(ps -axo command= | grep -E 'envs/x[23]/disk' | grep -v grep)\" ]"
check "--rm: gone after linoxs itself is killed; without, kept" "$(L ps -a --format '{{.Names}} {{.Status}}') $(ls "$LINOXS_HOME/envs" | xargs)" "x3 Exited (255) $E x3"
L run -d --name x5 alpine:3 sleep 300 >/dev/null; L pause x5 >/dev/null; kill -9 $(keeper x5)
check "killed while a container is paused: it starts again" "$(L start x5) $(L ps --format '{{.Names}} {{.State}}')" "x5 x5 running"
L rm -f x5 >/dev/null
check "and that one starts again" "$(L start x3; L ps --format '{{.Names}}'; L rm -f x3)" "x3
x3
x3"
python3 -I -c 'import socket,time; s=socket.socket(); s.bind(("127.0.0.1",18399)); s.listen(); print("up",flush=True); time.sleep(60)' >"$tmp/p" & busy=$!
wait_for grep -q up "$tmp/p"
out=$(L run -d --rm --name x4 -p 18399:80 alpine:3 sleep 300 2>&1); st=$?
check "--rm: gone if its port is taken, and it says why" "$st $(echo "$out" | grep -c 'cannot listen') $(ls "$LINOXS_HOME/envs" | xargs)" "125 1 $E"
kill $busy; wait $busy 2>/dev/null
check "--rm: 120 times so, 8 at a time" "$(python3 -I tools/m6/port-taken.py "$X" 120 2>&1)" "0 wrong, 0 left"
L run -d --rm --name x5 -v keepme:/k alpine:3 sh -c 'echo v >/k/f; sleep 300' >/dev/null
L restart -t 0 x5 >/dev/null; check "--rm: restart is not the end" "$(L ps --format '{{.Names}}')" x5
L stop -t 0 x5 >/dev/null
check "--rm: named volumes stay" "$(L ps -aq)$(L run -v keepme:/k alpine:3 cat /k/f </dev/null)" v; L volume rm keepme >/dev/null 2>&1

check "--rm: 60 at random moments, 8 at a time" "$(python3 -I tools/m6/container-rm.py "$X" 60 2>&1)" "0 wrong, 0 left"

# the image's own stop signal; output that nobody reads
L run -d --name n1 nginx:latest >/dev/null; wait_for sh -c "'$X' logs n1 2>&1 | grep -q 'start worker'"
L stop n1 >/dev/null; check "nginx's stop signal (SIGQUIT)" "$(L logs n1 2>&1 | grep -c 'signal 3 (SIGQUIT) received')" 1
L run -d --name o1 alpine:3 sh -c 'head -c 50000000 /dev/zero | tr "\0" x; echo; echo end; sleep 300' >/dev/null
wait_for sh -c "'$X' logs -n 1 o1 | grep -q end"
check "50 MB of output with nobody attached" "$(L logs o1 | wc -c | tr -d ' ')" 50000005
L logs -f o1 >/dev/null & f=$!; L rm -f o1 >/dev/null; wait $f; check "logs -f ends with the container" $? 0
L copy n1 n2 2>/dev/null; check "a copy has an ID of its own" "$(L ps -aq | sort -u | wc -l | tr -d ' ')" 2
L backup n1 "$tmp/b.tar.gz" 2>/dev/null; L restore "$tmp/b.tar.gz" n3 2>/dev/null
check "a restored container starts" "$(L start n3; L ps --format '{{.Names}}')" "n3
n3"
L rm -f n1 n2 n3 >/dev/null

# a terminal: leave with ^P ^Q, come back, end
python3 -I - "$X" >"$tmp/pty" 2>&1 <<'P'
import os, pty, select, subprocess, sys, time
X = sys.argv[1]
def term(*cmd):
    pid, fd = pty.fork()
    if pid == 0: os.execv(X, [X, *cmd])
    return pid, fd
def until(fd, what, t=20):
    got, end = b"", time.time() + t
    while what not in got and time.time() < end:
        if select.select([fd], [], [], .2)[0]:
            try: d = os.read(fd, 4096)
            except OSError: break
            if not d: break
            got += d
    return what in got
def ended(pid):
    for _ in range(200):
        p, st = os.waitpid(pid, os.WNOHANG)
        if p: return os.waitstatus_to_exitcode(st)
        time.sleep(.05)
    os.kill(pid, 9); return "hangs"
pid, fd = term("run", "-it", "--name", "t1", "alpine:3", "sh")
os.write(fd, b"v=kept; echo a$((1+1))b\n"); print("runs", until(fd, b"a2b"))
os.write(fd, b"\x10\x11"); print("left", until(fd, b"left it running"), ended(pid))
print("up", subprocess.run([X, "ps", "--format", "{{.Names}}"], capture_output=True, text=True).stdout.strip())
pid, fd = term("attach", "t1")
os.write(fd, b"echo $v$((2+3))\n"); print("back", until(fd, b"kept5"))
os.write(fd, b"exit 9\n"); until(fd, b"\0never", 3); print("ended", ended(pid))
pid, fd = term("exec", "-it", "nosuch", "sh"); print("none", ended(pid))
# other keys: a beginning of them that goes on otherwise is the program's, ^P ^Q too
pid, fd = term("run", "-it", "--name", "t2", "--detach-keys", "x,x,ctrl-a", "alpine:3", "sh")
os.write(fd, b"echo xx"); time.sleep(.3); os.write(fd, b"xy$((40+2))\n"); print("keys", until(fd, b"xxxy42"))
os.write(fd, b"stty raw -echo; head -c 4 | od -An -tx1\n"); time.sleep(1)
os.write(fd, b"\x10\x11x\x01"); print("theirs", until(fd, b"10 11 78 01"))
os.write(fd, b"\n"); time.sleep(.3); os.write(fd, b"xx\x01"); print("left", until(fd, b"left it running"), ended(pid))
pid, fd = term("attach", "--detach-keys", "ctrl-]", "t2"); time.sleep(.5)
os.write(fd, b"\x1d"); print("left", until(fd, b"left it running"), ended(pid))
P
check "a terminal, left with ^P ^Q and joined again" "$(tr '\n' ' ' <"$tmp/pty")" "runs True left True 0 up t1 back True ended 9 none 1 keys True theirs True left True 0 left True 0 "
L rm -f t2 >/dev/null 2>&1
L rm -f t1 >/dev/null 2>&1
check "nothing is left" "$(L ls | awk 'NR>1{print $1}') $(ls -A "$LINOXS_HOME/envs" | xargs)" "$E $E"
if [ $bad = 0 ]; then echo PASS; else echo FAIL; exit 1; fi

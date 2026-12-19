#!/bin/bash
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
trap 'for e in $(ls "$LINOXS_HOME/envs" 2>/dev/null); do "$X" rm -f "$e"; done >/dev/null 2>&1; rm -r "$tmp"' EXIT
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
L create $E --image debian:13 2>/dev/null
L run $E sh -c 'echo mine >/root/f' </dev/null
L run -d --name con alpine:3 sleep 300 >/dev/null
check "ps -a shows no environment, ls both" "$(L ps -a --format '{{.Names}}') $(L ls | awk 'NR>1{print $1}' | sort | xargs)" "con con $E"
L rm -f $(L ps -aq) >/dev/null; L container prune -f >/dev/null
check "rm -f \$(ps -aq) and prune leave it alone" "$(L run $E cat /root/f </dev/null)" mine
check "-d with an environment's name is refused" "$(L run -d $E 2>&1 | grep -c 'is an environment here')" 1
L start $E; check "start and stop of an environment as before" "$(L ls | awk '/running/{print $1}') $(L stop $E 2>&1) $(L ls | grep -c running)" "$E $E 0"

L run -d --name alpine alpine:3 sleep 300 >/dev/null
check "run IMAGE is the image, also if a container is called so" "$(L run --rm alpine:3 echo a </dev/null) $(L ps --format '{{.Names}}')" "a alpine"
check "shell-less exec in it" "$(L exec alpine echo b)" b
check "a throwaway run leaves nothing" "$(L run alpine:3 true </dev/null; L ps -aq | wc -l | tr -d ' ')" 1
L rm -f alpine >/dev/null

# --rm, whatever happens
vm() { ps -axo pid=,command= | awk -v d="envs/$1/disk.ext4" '/linoxs-vm/ && index($0, d) && !/awk/ {print $1}'; }
keeper() { ps -axo pid=,ppid= | awk -v v="$(vm "$1")" '$1==v{print $2}'; }
L run -d --rm --name x1 alpine:3 sleep 300 >/dev/null; kill -9 $(vm x1)
wait_for sh -c "! ls $LINOXS_HOME/envs/x1"
check "--rm: gone after its VM is killed" "$(ls "$LINOXS_HOME/envs" | xargs)" "$E"
L run -d --rm --name x2 alpine:3 sleep 300 >/dev/null; L run -d --name x3 alpine:3 sleep 300 >/dev/null
kill -9 $(keeper x2) $(keeper x3); wait_for sh -c "[ -z \"\$(ps -axo command= | grep -E 'envs/x[23]/disk' | grep -v grep)\" ]"
check "--rm: gone after linoxs itself is killed; without, kept" "$(L ps -a --format '{{.Names}} {{.Status}}') $(ls "$LINOXS_HOME/envs" | xargs)" "x3 Exited (255) $E x3"
check "and that one starts again" "$(L start x3; L ps --format '{{.Names}}'; L rm -f x3)" "x3
x3
x3"
python3 -I -c 'import socket,time; s=socket.socket(); s.bind(("127.0.0.1",18399)); s.listen(); print("up",flush=True); time.sleep(60)' >"$tmp/p" & busy=$!
wait_for grep -q up "$tmp/p"
out=$(L run -d --rm --name x4 -p 18399:80 alpine:3 sleep 300 2>&1); st=$?
check "--rm: gone if its port is taken, and it says why" "$st $(echo "$out" | grep -c 'cannot listen') $(ls "$LINOXS_HOME/envs" | xargs)" "125 1 $E"
kill $busy; wait $busy 2>/dev/null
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
P
check "a terminal, left with ^P ^Q and joined again" "$(tr '\n' ' ' <"$tmp/pty")" "runs True left True 0 up t1 back True ended 9 none 1 "
L rm -f t1 >/dev/null 2>&1
check "nothing is left" "$(L ls | awk 'NR>1{print $1}') $(ls -A "$LINOXS_HOME/envs" | xargs)" "$E $E"
if [ $bad = 0 ]; then echo PASS; else echo FAIL; exit 1; fi

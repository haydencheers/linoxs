#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# linoxs ssh: environments over SSH, for editors (plan D.2, decision 0015).
#
#   tools/env/ssh-test.sh
#
# Installs an SSH server from Debian's and Alpine's mirrors. Needs debian:13 and
# alpine:3 in LINOXS_HOME (default build/m6/store2). Does not touch ~/.ssh.
# Prints PASS/FAIL per check, then PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
X="$root/build/host/linoxs"; P=s-$$; A=$P-a; D=$P-b; fails=0
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-ssh.XXXXXX")" && pwd -P)
L() { tools/lib/timeout.pl 120 "$X" "$@"; }
S() { tools/lib/timeout.pl 60 ssh -F "$tmp/home/.ssh/config" "$@"; }	# as an editor does
end() {
	for e in $A $D; do
		[ -d "$LINOXS_HOME/envs/$e" ] || continue
		L env stop "$e"; L env rm "$e"
	done >/dev/null 2>&1
	rm -r "$tmp"
}
trap end EXIT
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
has() { # NAME GOT PART
	case $2 in *"$3"*) echo "PASS  $1";; *) echo "FAIL  $1"; echo "  got:  $2"; echo "  want: ...$3..."; fails=$((fails + 1));; esac
}

mkdir "$tmp/mac"; me=$(id -un | tr 'A-Z' 'a-z' | tr -cd 'a-z0-9_-')
L environment new $A debian:13 -v "$tmp/mac:/mac" -e 'SAVED=a "b" \c $d' 2>"$tmp/e1" </dev/null & L environment new $D alpine:3 2>"$tmp/e2" </dev/null & wait
# As environments made before 20 Dec 2026: gui's user must not change by this
rm "$LINOXS_HOME/envs/$D/person"
out=$(L ssh --stdio $A.linoxs 2>&1 </dev/null); check "without a server it says what to do" "$out" "linoxs: $A has no SSH server: linoxs ssh $A installs one"
L ssh $A 'id -un; pwd; echo "$SAVED"; exit 7' </dev/null >"$tmp/a" 2>"$tmp/ea"; echo "status $?" >>"$tmp/a" &
L ssh $D 'id -un; id -u; pwd' </dev/null >"$tmp/d" 2>"$tmp/ed" & wait
check "Debian: user, home, variables, exit status" "$(cat "$tmp/a")" "$me
/home/$me
a \"b\" \\c \$d
status 7"
check "Alpine" "$(cat "$tmp/d")" "$me
$(id -u)
/home/$me"
check "installing says only this" "$(sed 1q "$tmp/ea") $(wc -l <"$tmp/ea" | xargs)" "linoxs: installing an SSH server in $A 3"
check "gui in an older environment is the Mac user's too (5fbcfa5)" "$(LINOXS_WINDOW_TEST=/dev/null L gui $D sh -c 'id -un >&2' </dev/null 2>&1)" "$me"

# ~/.ssh/config: only when asked, at the top, once, through a link
mkdir -p "$tmp/home/.ssh" "$tmp/dot"; printf 'Host mine\n\tUser x\n' >"$tmp/dot/config"; ln -s ../../dot/config "$tmp/home/.ssh/config"
before=$(ls -la ~/.ssh 2>/dev/null)
HOME="$tmp/home" L ssh --config 2>/dev/null; HOME="$tmp/home" L ssh --config 2>/dev/null
check "the user's config: one line first, the rest kept, a link still" \
	"$(cat "$tmp/dot/config"; [ -L "$tmp/home/.ssh/config" ] && echo link)" "Include \"$LINOXS_HOME/ssh/config\"

Host mine
	User x
link"
check "the real one was left alone" "$(ls -la ~/.ssh 2>/dev/null)" "$before"

check "ssh by itself, also as root" "$(S $A.linoxs id -un </dev/null) $(S root@$A.linoxs id -un </dev/null)" "$me root"
check "a terminal" "$(S -tt $A.linoxs tty </dev/null 2>/dev/null | tr -d '\r')" /dev/pts/0
head -c 50000000 /dev/urandom >"$tmp/big"
printf 'put %s /mac/up\nget /mac/up %s\n' "$tmp/big" "$tmp/down" | tools/lib/timeout.pl 60 sftp -q -b - -F "$tmp/home/.ssh/config" $A.linoxs >/dev/null
cmp "$tmp/big" "$tmp/down" && cmp "$tmp/big" "$tmp/mac/up"; check "50 MB by SFTP, there and back" "$? $(stat -f %u "$tmp/mac/up")" "0 $(id -u)"
for i in 1 2 3 4 5 6 7 8; do S $A.linoxs "echo $i" </dev/null & done >"$tmp/par" 2>&1; wait
check "eight connections at once" "$(sort "$tmp/par" | xargs)" "1 2 3 4 5 6 7 8"

# What editors do: a server inside that is reached through forwarded ports
p1=$((34000 + $$ % 900)); p2=$((p1 + 1000)); p3=$((p1 + 2000))
python3 -I -c 'import http.server as h, sys
class H(h.BaseHTTPRequestHandler):
    def do_GET(s): s.send_response(200); s.end_headers(); s.wfile.write(b"from the Mac\n")
    def log_message(s, *a): pass
h.HTTPServer(("127.0.0.1", int(sys.argv[1])), H).serve_forever()' $p3 & mac=$!
serve='use IO::Socket::INET; $s=IO::Socket::INET->new(LocalAddr=>"127.0.0.1:8431",Listen=>5,ReuseAddr=>1) or die; $|=1; print "ready\n"; for(1..2){$c=$s->accept; <$c>; print $c "HTTP/1.0 200 OK\r\n\r\nfrom inside\n"; close $c}
	$m=IO::Socket::INET->new("127.0.0.1:8432") or die; print $m "GET / HTTP/1.0\r\n\r\n"; while(<$m>){$l=$_} print $l'
printf '%s' "$serve" | S -L 127.0.0.1:$p1:127.0.0.1:8431 -D 127.0.0.1:$p2 -R 127.0.0.1:8432:127.0.0.1:$p3 $A.linoxs 'perl -' >"$tmp/fwd" 2>&1 & s=$!
for _ in $(seq 200); do grep -q ready "$tmp/fwd" && break; kill -0 $s 2>/dev/null || break; sleep 0.05; done
check "ports: -L, -D" "$(curl -s --max-time 10 http://127.0.0.1:$p1/) $(curl -s --max-time 10 --socks5-hostname 127.0.0.1:$p2 http://127.0.0.1:8431/)" "from inside from inside"
wait $s; kill $mac; wait $mac 2>/dev/null
check "ports: -R" "$(tail -1 "$tmp/fwd")" "from the Mac"

# An editor leaves a server behind; a lost connection must not keep anything
ssh -F "$tmp/home/.ssh/config" $A.linoxs 'nohup sleep 1000 >/dev/null 2>&1 & echo up; sleep 1000' </dev/null >"$tmp/left" 2>/dev/null & s=$!
for _ in $(seq 200); do grep -q up "$tmp/left" && break; sleep 0.05; done
kill -9 $s; wait $s 2>/dev/null
for _ in $(seq 200); do L ls | awk -v n=$A '$1 == n' | grep -q running || break; sleep 0.05; done
check "the environment stops when ssh is killed" "$(L ls | awk -v n=$A '$1 == n' | grep -c running)" 0
[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }

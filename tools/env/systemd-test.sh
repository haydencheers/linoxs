#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# create --init systemd (decision 0016): Debian, Ubuntu and Fedora, with
# PostgreSQL and nginx (and Docker in Debian) as services.
#
#   tools/env/systemd-test.sh
#
# The first time it makes environments called systemd-debian, -ubuntu and
# -fedora in LINOXS_HOME (default build/m6/store2), which needs the network and
# some minutes, and keeps them; each run works on copies. Needs alpine:3 too.
# Prints PASS/FAIL per check, then PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
X="$root/build/host/linoxs"; T="$root/tools/lib/timeout.pl"
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-systemd.XXXXXX")" && pwd -P)
L() { "$T" 90 "$X" "$@"; }
R() { L env run "$@" </dev/null; }
end() {
	for e in sd-$$-debian sd-$$-ubuntu sd-$$-fedora sd-$$-alpine; do
		[ -d "$LINOXS_HOME/envs/$e" ] || continue
		L env stop -t 1 "$e"; L env rm "$e"
	done >/dev/null 2>&1
	rm -r "$tmp"
}
trap end EXIT
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $D: $1"; else
		echo "FAIL  $D: $1"; echo "  got:  $2"; echo "  want: $3"; fi
}
now() { perl -MTime::HiRes=time -e 'printf "%d", time * 1000'; }
vm() { ps -axo pid=,command= | awk -v d="envs/$1/disk.ext4" '/linoxs-vm/ && index($0, d) && !/awk/ {print $1}'; }

base() { # DISTRO IMAGE INSTALL
	[ -d "$LINOXS_HOME/envs/systemd-$1" ] && return
	"$X" environment new "systemd-$1" "$2" --init systemd && "$T" 500 "$X" env run "systemd-$1" sh -ec "$3" </dev/null >/dev/null &&
		L env stop "systemd-$1"
}
apt='export DEBIAN_FRONTEND=noninteractive; apt-get update -qq; apt-get install -y -qq systemd-sysv dbus libpam-systemd dbus-user-session sudo postgresql nginx'

distro() { # DISTRO PORT
	local D=$1 E=sd-$$-$1 t
	check "copied" "$(L copy "systemd-$D" $E 2>&1)" "linoxs: copied systemd-$D to $E"
	mkdir "$tmp/$D"; echo mac >"$tmp/$D/f"
	SQL() { R $E sudo -u postgres psql -Atqc "$1" 2>&1; }
	L env start -p "127.0.0.1:$2:80" -v "$tmp/$D:/share" -v "$tmp/$D:/tmp/in" $E
	check "up, and all services well" "$(R $E sh -c 'systemctl is-system-running; systemctl --failed --no-legend --no-pager; systemctl is-active postgresql nginx dbus systemd-logind' | xargs)" "running active active active active"
	check "nginx, from the Mac" "$(curl -s -m 10 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$2/" | sed 's/403/200/')" 200
	check "shared folders, below /tmp too" "$(R $E sh -c 'cat /share/f /tmp/in/f; echo lx >/share/g'; cat "$tmp/$D/g")" "$(printf 'mac\nmac\nlx')"
	check "its host name" "$(R $E sh -c 'uname -n; cat /etc/hostname' | xargs)" "$E $E"
	SQL 'create table t(i int); insert into t values (1), (2)'
	check "PostgreSQL answers" "$(SQL 'select count(*) from t')" 2
	check "the journal" "$(R $E sh -c 'logger -t mine hello; journalctl --sync; journalctl -t mine -o cat --no-pager')" hello
	check "a timer" "$(R $E sh -c 'systemd-run -q --on-active=1 --timer-property=AccuracySec=100ms touch /var/tmp/t; for i in $(seq 50); do [ -e /var/tmp/t ] && break; sleep 0.1; done; ls /var/tmp/t')" /var/tmp/t
	# programs, as without systemd
	check "a program's input, output and exit status" "$(echo in | L env run $E sh -c 'cat; echo err >&2; exit 7' 2>&1; echo $?)" "$(printf 'in\nerr\n7')"
	check "a program that is not there" "$(R $E nosuch >/dev/null 2>&1; echo $?)" 127
	printf '#!/bin/sh\necho "$1" >%s/link-%s\n' "$tmp" $1 >"$tmp/opener-$1"; chmod +x "$tmp/opener-$1"
	check "a link opens on the Mac" "$(LINOXS_OPEN="$tmp/opener-$1" R $E sh -c '$BROWSER https://example.org/'
		for _ in $(seq 100); do [ -s "$tmp/link-$1" ] && break; sleep 0.1; done; cat "$tmp/link-$1")" https://example.org/
	"$X" env run $E sleep 60 </dev/null & t=$!
	for _ in $(seq 100); do L env top $E | grep -q 'sleep 60' && break; done
	kill -INT $t; wait $t; check "^C reaches it" "$?" 130
	check "top shows systemd and its services" "$(L env top $E | grep -cE 'systemd --system|nginx: master')" 2
	check "cp, also to /run, which is new at each start" "$(L env cp "$tmp/$D/f" $E:/run/x && L env cp $E:/run/x "$tmp/$D/h" && R $E cat /run/x)" mac
	check "a terminal has its name, and job control" "$(python3 -I - "$X" $E <<'P'
import os, pty, sys
out = b""
pid, fd = pty.fork()
if not pid: os.execv(sys.argv[1], [sys.argv[1], "env", "run", sys.argv[2], "bash", "-ic", "tty; jobs; cat /proc/1/comm"])
while True:
    try: b = os.read(fd, 4096)
    except OSError: break
    if not b: break
    out += b
os.waitpid(pid, 0)
w = out.decode().split()
print(w[0].rstrip("0123456789"), *w[1:])
P
)" "/dev/pts/ systemd"
	# logins
	check "a program is a login, with its own systemd and D-Bus" "$(R -u "$(id -un)" $E sh -c 'echo $XDG_RUNTIME_DIR $DBUS_SESSION_BUS_ADDRESS $(id -u) | sed "s/$(id -u)/N/g"; loginctl show-session -p Name -p Leader --value $XDG_SESSION_ID | sed "s/^$$\$/me/"; systemctl --user is-system-running; systemd-run --user --wait --pipe -q id -un' | sort | xargs)" "$(printf '%s\n' "/run/user/N unix:path=/run/user/N/bus N" me "$(id -un)" running "$(id -un)" | sort | xargs)"
	check "root's too" "$(R $E sh -c 'loginctl show-session -p Name --value $XDG_SESSION_ID; systemctl --user is-system-running' | xargs)" "root running"
	check "it ends with the program" "$(R $E sh -c 'sleep 0.3; loginctl --no-legend --no-pager | grep -vc manager')" 1
	check "its exit status" "$(R -u "$(id -un)" $E sh -c 'exit 9'; echo $?)" 9
	printf '[Service]\nExecStart=/bin/sleep 1000\n[Install]\nWantedBy=default.target\n' >"$tmp/$D/mine.service"
	check "a user's own service" "$(R -u "$(id -un)" $E sh -c 'mkdir -p ~/.config/systemd/user; cp /share/mine.service ~/.config/systemd/user/; systemctl --user daemon-reload; systemctl --user enable -q --now mine 2>/dev/null; systemctl --user is-active mine')" active
	if [ $D = debian ]; then
		cp tools/env/fuse.sh "$tmp/$D/fuse"
		check "file systems of programs (FUSE), by a user" "$(R -u "$(id -un)" $E sh /share/fuse 2>&1)" "$(printf '%s\n' 'written through: one two' '40 MB: True' 'mapped: hallo' 'a program runs from it' 'unmounted: 0' 'squashfs: hi')"
		check "Docker as a service" "$(R $E sh -c 'systemctl is-active docker; docker run --rm alpine:3 echo in a container 2>/dev/null' | xargs)" "active in a container"
	fi
	# stop and start
	t=$(now); L env stop $E >/dev/null; t=$(( $(now) - t ))
	check "stops in order, within 5 s" "$([ $t -lt 5000 ] && echo yes || echo "$t ms") $(grep -c 'killed\|unmounted cleanly' "$LINOXS_HOME/envs/$E/log")" "yes 0"
	L env start $E
	check "PostgreSQL was shut down, not killed" "$(R $E sh -c 'cat /var/log/postgresql/*.log /var/lib/pgsql/data/log/*.log 2>/dev/null | grep -c "not properly shut down"') $(SQL 'select count(*) from t')" "0 2"
	check "also if what is installed is asked for only now" "$(R --init systemd $E cat /proc/1/comm 2>&1 | tail -1 | grep -c 'stop')" 1
	# what runs until it is down ends with it, so ask until it is there again
	R $E touch /run/before; R $E systemctl reboot
	end=$(( $(now) + 60000 ))	# one minute in all, not 200 tries of R's own limit
	for _ in $(seq 200); do t=$(R $E sh -c 'systemctl is-system-running; ls /run/before 2>/dev/null' 2>/dev/null); [ "$t" = running ] || [ "$(now)" -gt $end ] && break; sleep 0.05; done
	check "systemctl reboot" "$t" running
	R $E systemctl poweroff; for _ in $(seq 200); do [ -z "$(vm $E)" ] && break; sleep 0.05; done
	check "systemctl poweroff stops the environment" "$(vm $E)$(L ls | awk -v e=$E '$1 == e' | grep -c running)" 0
	# killed, then started again
	L env start $E; SQL 'insert into t values (3)'; kill -9 "$(vm $E)"; for _ in $(seq 100); do [ -z "$(vm $E)" ] && break; sleep 0.05; done
	check "killed: starts again, nothing lost" "$(R $E systemctl is-system-running) $(L env start $E; SQL 'select count(*) from t')" "running 3"
	# a service that does not want to end
	R $E sh -c 'printf "[Service]\nExecStart=/bin/sh -c \"trap : TERM; while :; do sleep 1; done\"\nTimeoutStopSec=300\n" >/etc/systemd/system/slow.service; systemctl start slow'
	t=$(now); L env stop -t 2 $E >/dev/null; t=$(( $(now) - t ))
	check "stop -t ends one that does not want to" "$([ $t -gt 1900 ] && [ $t -lt 6000 ] && echo yes || echo "$t ms")" yes
	# started while it is booting
	(R $E echo one & R $E echo two & wait) | sort >"$tmp/$D/two"
	check "two programs at once while it starts" "$(xargs <"$tmp/$D/two")" "one two"
}

base debian debian:13 "$apt docker.io iptables" & base ubuntu ubuntu:24.04 "$apt" &
base fedora fedora:43 'dnf install -y -q systemd sudo postgresql-server nginx; postgresql-setup --initdb; systemctl enable postgresql nginx' &
wait
fuse='command -v bindfs >/dev/null || { apt-get update -qq; DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends bindfs squashfuse squashfs-tools python3; }'
"$T" 300 "$X" env run systemd-debian sh -c "$fuse" </dev/null >/dev/null 2>&1; L env stop systemd-debian >/dev/null 2>&1
p=$((28000 + $$ % 3900))
distro debian $p >"$tmp/1" 2>&1 & distro ubuntu $((p + 1)) >"$tmp/2" 2>&1 & distro fedora $((p + 2)) >"$tmp/3" 2>&1 &
{
	D=alpine
	L environment new sd-$$-alpine alpine:3 --init systemd 2>/dev/null
	check "without systemd in it: says so, and runs the program" "$(R sd-$$-alpine sh -c 'echo ran; exit 3' 2>&1 | sed -n '1s/ in this.*//p; $p'; R sd-$$-alpine sh -c 'exit 3' 2>/dev/null; echo $?)" "$(printf 'linoxs: systemd is not installed\nran\n3')"
	check "not for containers and one-off runs" "$(L run --init systemd alpine:3 true 2>&1 | grep -c 'is for environments')$(L run -d --init systemd alpine:3 true 2>&1 | grep -c 'is for environments')" 11
	check "docker's --init stays docker's" "$(L run --init alpine:3 echo a </dev/null) $(L run --init=true alpine:3 echo b </dev/null)" "a b"
} >"$tmp/4" 2>&1 &
wait
cat "$tmp/1" "$tmp/2" "$tmp/3" "$tmp/4"
if grep -q '^FAIL' "$tmp/1" "$tmp/2" "$tmp/3" "$tmp/4"; then echo FAIL; exit 1; fi
echo PASS

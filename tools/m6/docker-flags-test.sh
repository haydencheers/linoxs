#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# docker run's command lines, unchanged, with linoxs run (plan B.4).
#
#   tools/m6/docker-flags-test.sh
#
# Needs debian:13 and linoxs-perf:1 (python3, nginx) in the store LINOXS_HOME
# (default: the M6 test store). Prints PASS/FAIL per check, then PASS or FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
B="$root/build/host/linoxs"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-flags.XXXXXX")
p=$((20000 + $$ % 400 * 10))
fails=0
D() { "$root/tools/lib/timeout.pl" 60 "$B" run "$@" </dev/null 2>&1; }
check() {	# check NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
has() {	# has NAME GOT PART
	case "$2" in *"$3"*) echo "PASS  $1" ;; *)
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: ...$3..."; fails=$((fails + 1)) ;; esac
}
page() { for _ in $(seq 100); do curl -gsf -m 2 "$1" && return; sleep 0.1; done; echo "no answer"; }

echo hello >"$tmp/file"
mkdir "$tmp/dir" && echo inside >"$tmp/dir/f"

check "docker run --rm -it IMAGE CMD" "$(D --rm -it debian:13 echo ok)" ok
check "a full image name" "$(D --rm docker.io/library/debian:13 echo ok)" ok
check "--name=value forms" "$(D --rm --name=x --env=A=1 --workdir=/usr --user=1:2 debian:13 sh -c 'echo $A $(pwd) $(id -u):$(id -g)')" "1 /usr 1:2"
check "-eA=1 -w/usr, letters together" "$(D -ite A=1 -eB=2 -w/usr debian:13 sh -c 'echo $A $B $(pwd)')" "1 2 /usr"
check "options after the image are the program's" "$(D debian:13 echo --rm -v)" "--rm -v"
check "--hostname, -h" "$(D --hostname a1 debian:13 hostname; D -h b2 debian:13 hostname)" "a1
b2"
check "-v one file" "$(D -v "$tmp/file:/etc/app/conf:ro" debian:13 sh -c 'cat /etc/app/conf; ls /etc/app; echo x 2>/dev/null >/etc/app/conf || echo read-only')" "hello
conf
read-only"
D -v "$tmp/file:/f" debian:13 sh -c 'echo more >>/f' >/dev/null
check "-v one file, written" "$(tr '\n' ' ' <"$tmp/file")" "hello more "
check "-v directory, docker's options" "$(D -v "$tmp/dir:/d:ro,z" -v "$tmp/dir:/e:cached" debian:13 cat /d/f /e/f | tr '\n' ' ')" "inside inside "
D -v "$tmp/new/one:/d" debian:13 touch /d/x >/dev/null
check "-v makes a missing directory" "$(ls "$tmp/new/one")" x
has "-v with a bad volume name is refused" "$(D -v _data:/d debian:13 true)" "not a volume's name"
check "--mount bind" "$(D --mount "type=bind,source=$tmp/dir,target=/d,readonly" debian:13 sh -c 'cat /d/f; touch /d/y 2>/dev/null || echo read-only' | tr '\n' ' ')" "inside read-only "
has "--mount of a missing source fails" "$(D --mount "type=bind,src=$tmp/no,dst=/d" debian:13 true)" "No such file"
check "--tmpfs, --mount type=tmpfs" "$(D --tmpfs /a:rw,noexec,size=8m --mount type=tmpfs,dst=/b debian:13 sh -c 'grep -c " /[ab] tmpfs" /proc/mounts; df -m /a | tail -1 | tr -s " " | cut -d" " -f2' | tr '\n' ' ')" "2 8 "
check "--network none" "$(D --network none debian:13 sh -c 'ls /sys/class/net | grep -c eth')" 0
has "a network that is not there is refused" "$(D --network=mine debian:13 true)" "network mine not found"
has "--network host is refused" "$(D --network host debian:13 true)" "a machine of its own"
check "--add-host, host.docker.internal" "$(D --add-host db:10.1.2.3 debian:13 sh -c 'getent hosts db host.docker.internal; grep localhost /etc/hosts' | awk '{print $1}' | tr '\n' ' ')" "10.1.2.3 10.0.2.2 127.0.0.1 ::1 "
check "--cpus 1.5 -m 1g" "$(D --cpus 1.5 -m 1g debian:13 sh -c 'nproc; awk "/MemTotal/ {print (\$2 > 900000)}" /proc/meminfo' | tr '\n' ' ')" "2 1 "
has "--platform windows/amd64 is refused" "$(D --platform windows/amd64 debian:13 true)" "--platform"
check "-d --rm gives an ID (more: container-test.sh)" "$(D -d --rm debian:13 true | grep -cE '^[0-9a-f]{64}$')" 1
has "an unknown option is refused" "$(D --isolation=x debian:13 true)" "unknown option --isolation"
D --help >"$tmp/h"; check "--help" "$? $(head -1 "$tmp/h" | cut -c1-17)" "0 usage: linoxs run"
check "--ulimit" "$(D --ulimit nofile=100:200 --ulimit core=0 --ulimit=memlock=-1 debian:13 bash -c 'ulimit -Sn; ulimit -Hn; ulimit -c; ulimit -l' | tr '\n' ' ')" "100 200 0 unlimited "
check "--sysctl, --domainname, --umask" "$(D --sysctl net.core.somaxconn=99 --sysctl net.ipv4.ip_forward=1 --domainname nis --umask 027 debian:13 sh -c 'cat /proc/sys/net/core/somaxconn /proc/sys/net/ipv4/ip_forward /proc/sys/kernel/domainname; umask' | tr '\n' ' ')" "99 1 nis 0027 "
has "an unknown --sysctl is an error" "$(D --sysctl net.no.such=1 debian:13 true)" "no such setting"
check "--read-only, but not what is mounted" "$(D --read-only --tmpfs /run -v "$tmp/dir:/d" debian:13 sh -c 'for f in /x /etc/x /run/x /dev/shm/x /d/x; do (echo 1 >$f) 2>/dev/null && echo $f; done' | tr '\n' ' ')" "/run/x /dev/shm/x /d/x "
check "--shm-size" "$(D --shm-size 64m debian:13 df -k --output=size /dev/shm | tail -1 | tr -d ' ')" 65536
check "--group-add, by number and name" "$(D -u 1000:1000 --group-add 44 --group-add audio debian:13 id -G)" "1000 29 44"
has "--group-add of an unknown group fails" "$(D --group-add nobodys debian:13 true)" "no matching entry"
check "--dns, --dns-search, --dns-option" "$(D --dns 1.1.1.1 --dns=9.9.9.9 --dns-search a.example --dns-search b.example --dns-option ndots:2 debian:13 cat /etc/resolv.conf | tr '\n' '|')" "nameserver 1.1.1.1|nameserver 9.9.9.9|search a.example b.example|options ndots:2|"
check "without --dns, names are found through the Mac" "$(D --dns-search a.example debian:13 cat /etc/resolv.conf | tr '\n' '|')" "nameserver 10.0.2.3|search a.example|"
check "--cap-drop ALL --cap-add" "$(D --cap-drop ALL --cap-add CAP_NET_BIND_SERVICE --cap-add=chown debian:13 grep -E 'Cap(Eff|Bnd)' /proc/self/status | tr -s '\t\n' ' ')" "CapEff: 0000000000000401 CapBnd: 0000000000000401 "
check "--cap-drop takes the right away" "$(D --cap-drop=MKNOD debian:13 sh -c 'mknod /tmp/n c 1 3 2>/dev/null || echo refused; chown 5 /etc/issue && echo chown')" "refused
chown"
has "an unknown capability is an error" "$(D --cap-drop NO_SUCH debian:13 true)" "no such capability"
check "--pids-limit" "$(D --pids-limit 8 debian:13 bash -c 'exec 2>/dev/null; cat /sys/fs/cgroup/linoxs/pids.max; for i in 1 2 3 4 5 6 7 8 9 10; do sleep 5 & done; echo made all' | tr '\n' ' ')" "8 "
check "--pids-limit -1, none" "$(D --pids-limit=-1 debian:13 cat /sys/fs/cgroup/linoxs/pids.max)" max
check "--security-opt" "$(D --security-opt seccomp=unconfined --security-opt no-new-privileges debian:13 grep NoNewPrivs /proc/self/status | tr -d '\t')" "NoNewPrivs:1"
has "a seccomp filter of one's own is refused" "$(D --security-opt seccomp=my.json debian:13 true)" "not supported"
has "--sig-proxy=false is refused" "$(D --sig-proxy=false debian:13 true)" "always passed on"
has "a malformed --ulimit is refused" "$(D --ulimit nofile debian:13 true)" "NAME=SOFT"
check "./PROGRAM is still the Mac's" "$(cd build/m4/bin && D ./busybox echo mac)" mac

# Ports: one, a range, IPv6, a free one, UDP range
D -p$p:8000 -p $((p+1))-$((p+2)):8001-8002 -p "[::1]:$((p+3)):8000" -p 8002 -p $((p+4))-$((p+5)):9000-9001/udp \
	linoxs-perf:1 python3 -c '
import http.server, threading, socket
def udp(port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.bind(("", port))
    while True:
        d, a = s.recvfrom(100); s.sendto(b"%d " % port + d, a)
for q in 9000, 9001: threading.Thread(target=udp, args=(q,)).start()
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.send_response(200); self.end_headers(); self.wfile.write(b"port %d" % self.server.server_port)
    def log_message(self, *a): pass
for q in 8000, 8001, 8002: threading.Thread(target=http.server.HTTPServer(("", q), H).serve_forever).start()
' >"$tmp/ports" &
check "-pHOST:GUEST" "$(page http://127.0.0.1:$p/)" "port 8000"
check "localhost by IPv6" "$(page "http://[::1]:$p/")" "port 8000"
check "-p with ranges" "$(page http://127.0.0.1:$((p+1))/) $(page http://127.0.0.1:$((p+2))/)" "port 8001 port 8002"
check "-p [::1]:HOST:GUEST" "$(page "http://[::1]:$((p+3))/")" "port 8000"
free=$(sed -n 's/^linoxs: port 8002 is at //p' "$tmp/ports")
check "-p GUEST: a free port" "$(page "http://$free/")" "port 8002"
check "-p UDP range" "$(for q in 4 5; do echo hi | nc -u -w 1 127.0.0.1 $((p+q)); done | tr '\n' ' ')" "9000 hi 9001 hi "
has "a port in use is an error" "$(D -p $p:80 debian:13 true)" "cannot listen on 127.0.0.1:$p/tcp"
has "ranges must match" "$(D -p 8000-8002:80 debian:13 true)" "differ in length"
vm=$(lsof -nP -tiTCP:$p -sTCP:LISTEN | head -1); [ -n "$vm" ] && kill "$vm"
wait

E=t-$$-flags
L() { "$root/tools/lib/timeout.pl" 90 "$B" "$@" </dev/null 2>&1; }
L environment new $E debian:13 --hostname=box --add-host db:10.1.2.3 --ulimit nofile=77 --cap-drop=ALL --cap-add chown --shm-size 1m --read-only --pids-limit -1 -v "$tmp/file:/conf:ro" --tmpfs /scratch >/dev/null
check "an environment keeps these options" "$(L env run $E sh -c 'hostname; getent hosts db | cut -d" " -f1; head -1 /conf; grep -c " /scratch tmpfs" /proc/mounts' | tr '\n' ' ')" "box 10.1.2.3 hello 1 "
check "and the settings" "$(L env run $E bash -c 'ulimit -n; grep CapEff /proc/self/status | cut -f2; df -k --output=size /dev/shm | tail -1 | tr -d " "; (echo >/x) 2>/dev/null || echo read-only' | tr '\n' ' ')" "77 0000000000000001 1024 read-only "
L env start $E >/dev/null
has "settings wait for its next start" "$(L env run --umask 077 $E true)" "already running"
check "and a second start adds nothing twice" "$(L env stop $E >/dev/null; L env run $E grep -c db /etc/hosts)" 1
L env stop $E; L env rm $E

[ $fails = 0 ] && echo PASS || { echo FAIL; exit 1; }

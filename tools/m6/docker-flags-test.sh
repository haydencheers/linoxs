#!/bin/bash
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
p=$((20000 + $$ % 1000 * 10))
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
has "-v with a volume name is refused" "$(D -v data:/d debian:13 true)" "volumes with a name are not supported"
check "--mount bind" "$(D --mount "type=bind,source=$tmp/dir,target=/d,readonly" debian:13 sh -c 'cat /d/f; touch /d/y 2>/dev/null || echo read-only' | tr '\n' ' ')" "inside read-only "
has "--mount of a missing source fails" "$(D --mount "type=bind,src=$tmp/no,dst=/d" debian:13 true)" "No such file"
check "--tmpfs, --mount type=tmpfs" "$(D --tmpfs /a:rw,noexec,size=8m --mount type=tmpfs,dst=/b debian:13 sh -c 'grep -c " /[ab] tmpfs" /proc/mounts; df -m /a | tail -1 | tr -s " " | cut -d" " -f2' | tr '\n' ' ')" "2 8 "
check "--network none" "$(D --network none debian:13 sh -c 'ls /sys/class/net | grep -c eth')" 0
has "other networks are refused" "$(D --network=mine debian:13 true)" "there is only none"
check "--add-host, host.docker.internal" "$(D --add-host db:10.1.2.3 debian:13 sh -c 'getent hosts db host.docker.internal; grep localhost /etc/hosts' | awk '{print $1}' | tr '\n' ' ')" "10.1.2.3 10.0.2.2 127.0.0.1 ::1 "
check "--cpus 1.5 -m 1g" "$(D --cpus 1.5 -m 1g debian:13 sh -c 'nproc; awk "/MemTotal/ {print (\$2 > 900000)}" /proc/meminfo' | tr '\n' ' ')" "2 1 "
has "--platform linux/amd64 is refused" "$(D --platform linux/amd64 debian:13 true)" "only linux/arm64"
has "-d is refused, with advice" "$(D -d debian:13 true)" "linoxs start"
has "an unknown option is refused" "$(D --isolation=x debian:13 true)" "unknown option --isolation"
D --help >"$tmp/h"; check "--help" "$? $(head -1 "$tmp/h" | cut -c1-17)" "0 usage: linoxs run"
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
L create $E --image debian:13 --hostname=box --add-host db:10.1.2.3 -v "$tmp/file:/conf:ro" --tmpfs /scratch >/dev/null
check "an environment keeps these options" "$(L run $E sh -c 'hostname; getent hosts db | cut -d" " -f1; head -1 /conf; grep -c " /scratch tmpfs" /proc/mounts' | tr '\n' ' ')" "box 10.1.2.3 hello 1 "
check "and a second start adds nothing twice" "$(L stop $E >/dev/null; L run $E grep -c db /etc/hosts)" 1
L stop $E; L rm $E

[ $fails = 0 ] && echo PASS || { echo FAIL; exit 1; }

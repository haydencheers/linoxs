#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# docker's options that came last (plan B.5): --ip, --link, --mac-address,
# --log-driver and --log-opt, --attach. PASS/FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
X=$root/build/host/linoxs
T="perl $root/tools/lib/timeout.pl"
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
P=ot$$
bad=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else printf 'FAIL  %s\n  got:  %s\n  want: %s\n' "$1" "$2" "$3"; bad=$((bad + 1)); fi; }
L() { $T 120 "$X" "$@"; }
clean() {
	for c in $P-a $P-b $P-log $P-none $P-att $P-alone; do "$X" rm -f $c >/dev/null 2>&1; done
	"$X" network rm $P-n >/dev/null 2>&1
}
trap clean EXIT

L network create $P-n >/dev/null || exit 1
base=$(L network inspect $P-n | python3 -I -c 'import json,sys; print(json.load(sys.stdin)[0]["IPAM"]["Config"][0]["Subnet"].rsplit(".",1)[0])')

# ---- --ip ----
L run -d --name $P-a --network $P-n --ip $base.50 alpine:3.21 sleep 300 >/dev/null
check "--ip: the container has that address" \
	"$(L inspect -f "{{(index .NetworkSettings.Networks \"$P-n\").IPAddress}}" $P-a)" "$base.50"
check "--ip: it is on eth0 inside" "$(L exec $P-a sh -c "ip -4 addr | grep -o '$base.50/24'")" "$base.50/24"
check "--ip: one in use is refused" \
	"$(L run --rm --network $P-n --ip $base.50 alpine:3.21 true 2>&1)" "linoxs: --ip $base.50: in use in network $P-n"
check "--ip: one outside the network is refused" \
	"$(L run --rm --network $P-n --ip 192.168.9.9 alpine:3.21 true 2>&1 | sed 's/ (.*//')" "linoxs: --ip 192.168.9.9: not in network $P-n"
check "--ip: without --network is refused" \
	"$(L run --rm --ip $base.51 alpine:3.21 true 2>&1)" "linoxs: --ip $base.51: with one --network NAME, whose address it is"
check "--ip6: refused with a reason" "$(L run --rm --ip6 fd00::5 alpine:3.21 true 2>&1)" \
	"linoxs: --ip6: networks here are IPv4 only (decision 0020)"

# ---- --link, and --mac-address on the same network ----
got=$(L run --rm --network $P-n --link $P-a:db --mac-address 02:42:ac:11:00:99 alpine:3.21 sh -c \
	'echo "db: $(grep -w db /etc/hosts | awk "{print \$1; exit}")"; echo "mac: $(cat /sys/class/net/eth0/address)"
	 echo "ping: $(ping -c1 -W3 db >/dev/null 2>&1 && echo yes)"')
line() { printf '%s\n' "$got" | sed -n "s/^$1: //p"; }
check "--link NAME:ALIAS: the alias is its address" "$(line db)" "$base.50"
check "--mac-address: eth0 has it" "$(line mac)" "02:42:ac:11:00:99"
check "--mac-address: and it reaches the other over the network" "$(line ping)" "yes"
L run -d --name $P-alone alpine:3.21 sleep 300 >/dev/null
check "--link to one on no shared network is refused" \
	"$(L run --rm --network $P-n --link $P-alone alpine:3.21 true 2>&1 | sed 's/; put.*//')" \
	"linoxs: --link $P-alone: $P-alone is on no network of this one's"
check "--mac-address: a group address is refused" \
	"$(L run --rm --mac-address 01:00:5e:00:00:01 alpine:3.21 true 2>&1)" \
	"linoxs: --mac-address 01:00:5e:00:00:01: that is a group address, not one machine's"

# ---- --log-opt max-size, max-file ----
L run -d --name $P-log --log-opt max-size=2k --log-opt max-file=3 alpine:3.21 \
	sh -c 'i=1; while [ $i -le 400 ]; do echo "line $i"; i=$((i + 1)); done; sleep 300' >/dev/null
for i in $(seq 50); do [ "$(L logs --tail 1 $P-log)" = "line 400" ] && break; sleep 0.2; done
d=$LINOXS_HOME/envs/$P-log
[ -d "$d" ] || d=$(dirname "$(L inspect -f '{{.LogPath}}' $P-log)")
check "max-file 3: the output and two older files, no more" "$(ls "$d" | grep -c '^output')" 3
check "max-size 2k: none much over it" "$(for f in "$d"/output*; do [ "$(wc -c <"$f")" -le 2200 ] || echo big; done)" ""
all=$(L logs $P-log)
check "logs: the last line" "$(printf '%s\n' "$all" | tail -1)" "line 400"
# The first may be the end of a line: a file is full at a byte, not at a line
check "logs: the older lines gone, the rest in order" \
	"$(printf '%s\n' "$all" | awk '{ n = $2 } NR == 2 && n < 100 { print "from " n } NR > 2 && n != last + 1 { print "gap at " n } { last = n }')" ""
check "logs --tail 5 spans the files" "$(L logs --tail 5 $P-log | head -1)" "line 396"
check "inspect: LogConfig" "$(L inspect -f '{{.HostConfig.LogConfig.Type}} {{index .HostConfig.LogConfig.Config "max-file"}}' $P-log)" "json-file 3"

L run -d --name $P-none --log-driver none alpine:3.21 echo hi >/dev/null
check "--log-driver none: nothing kept, and logs says so" "$(L logs $P-none 2>&1)" \
	"linoxs: $P-none: its --log-driver is none, so nothing was kept"
check "--log-driver syslog: refused with a reason" "$(L run --rm --log-driver syslog alpine:3.21 true 2>&1 | sed 's/ (.*//')" \
	"linoxs: --log-driver syslog: output is kept in a file of linoxs's own"

# ---- --attach ----
check "-a stdout: only standard output" \
	"$(L run --rm -a stdout alpine:3.21 sh -c 'echo out; echo err >&2' 2>&1)" "out"
check "-a stderr, a container: only standard error" \
	"$(L run --name $P-att -a stderr alpine:3.21 sh -c 'echo out; echo err >&2' 2>&1)" "err"
check "...and its log has both" "$(L logs $P-att 2>&1 | sort | tr '\n' ' ')" "err out "
check "-a stdout: input is not passed on" "$(echo given | L run --rm -i -a stdout alpine:3.21 sh -c 'cat; echo end')" "end"
check "-a with -d: refused, as docker" "$(L run -d -a stdout alpine:3.21 true 2>&1)" "linoxs: Conflicting options: -a and -d"

[ $bad = 0 ] && echo PASS || { echo "FAIL ($bad)"; exit 1; }

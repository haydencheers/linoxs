# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: yes
#
# A firewall rule must actually change behaviour: a local HTTP request
# succeeds, is rejected once an iptables (nft backend) rule is added, and
# succeeds again once it is removed. Accepting the rule is not enough.

apt_install iptables curl python3

python3 -m http.server 8099 --bind 127.0.0.1 >/dev/null 2>&1 &
i=0
until curl -sf -m 2 -o /dev/null http://127.0.0.1:8099/; do
	i=$((i + 1)); [ $i -gt 25 ] && fail "test server unreachable before any rule (probe invalid)"
	sleep 0.2
done

iptables -A INPUT -p tcp --dport 8099 -j REJECT --reject-with tcp-reset 2>/tmp/ipt ||
	fail "iptables rejected the rule: $(cat /tmp/ipt)"
curl -sf -m 3 -o /dev/null http://127.0.0.1:8099/ &&
	fail "rule accepted but traffic not filtered"

iptables -D INPUT -p tcp --dport 8099 -j REJECT --reject-with tcp-reset ||
	fail "could not delete rule"
curl -sf -m 3 -o /dev/null http://127.0.0.1:8099/ ||
	fail "traffic still blocked after rule removed"

pass "iptables rule filters and unfilters traffic"

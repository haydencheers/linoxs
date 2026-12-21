# SPDX-License-Identifier: GPL-2.0
# image: linoxs-m0:1
# kind: probe
# privileged: no
#
# fork() without exec from a multithreaded process: a minimal Python case,
# then Redis BGSAVE (Redis forks to snapshot while its background threads
# run). Carrick refuses this pattern with EAGAIN by design.

apt_install python3 redis-server redis-tools

out=$(python3 - <<'EOF' 2>&1
import os, threading, time
stop = False
def spin():
    while not stop:
        time.sleep(0.001)
ts = [threading.Thread(target=spin) for _ in range(4)]
for t in ts:
    t.start()
try:
    pid = os.fork()
except OSError as e:
    print("FORK_ERRNO", e.errno)
    stop = True
    raise SystemExit
if pid == 0:
    os._exit(7)
_, st = os.waitpid(pid, 0)
stop = True
for t in ts:
    t.join()
print("CHILD_EXIT", os.waitstatus_to_exitcode(st))
EOF
)
echo "$out" | grep -q '^CHILD_EXIT 7$' || fail "python fork with threads: $out"

redis-server --daemonize yes --save '' --dir /tmp --logfile /tmp/redis.log ||
	fail "redis-server did not start"
i=0
until redis-cli ping 2>/dev/null | grep -q PONG; do
	i=$((i + 1)); [ $i -gt 50 ] && fail "redis not answering"; sleep 0.2
done
seq 1 100000 | awk '{ print "SET key:" $1 " value:" $1 }' |
	redis-cli --pipe >/dev/null 2>&1 || fail "redis populate failed"
redis-cli bgsave >/dev/null || fail "BGSAVE rejected"
i=0
while redis-cli info persistence | grep -q 'rdb_bgsave_in_progress:1'; do
	i=$((i + 1)); [ $i -gt 300 ] && fail "BGSAVE did not finish"; sleep 0.2
done
redis-cli info persistence | grep -q 'rdb_last_bgsave_status:ok' ||
	fail "BGSAVE failed: $(tail -3 /tmp/redis.log)"

pass "fork with threads and Redis BGSAVE work"

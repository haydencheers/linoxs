# System calls through a queue: spike, stages 1 and 2 (plan P.8)

**Machine.** Apple M4 Pro, 24 GB, macOS 26.7.3. Other programs ran as usual
(not a quiet machine). linoxs at the commit that adds this file; kernel branch
`linoxs` at the commit "P.8 spike".

**Method.** `tools/syscalls/qsc.c`, built static in Alpine, run with
`linoxs run --no-net --cpus N -v build/qsc:/s alpine:3 /s/qsc`, five rounds,
alternating queue off and on (`LINOXS_QUEUE=0/1`) and 1 and 4 CPUs. Each figure
is the mean of 500,000 calls in one round (250,000 pairs for the pipe). The
table shows the median of the five rounds and their range. Raw output:
`rounds.txt`. CPU time comes from `/usr/bin/time -p` around the whole run.

| ns per call (median of 5) | queue off, 1 CPU | queue on, 1 CPU | queue on, 4 CPUs |
|---|---|---|---|
| `getppid`, ordinary trap | 790 (780 to 794) | 1063 (1060 to 1065) | 1108 (1059 to 1120) |
| `read` 1 byte of /dev/zero, ordinary trap | 764 (752 to 765) | 1005 (996 to 1009) | 1043 (1003 to 1051) |
| `getppid` through the queue | | 142 (138 to 142) | 141 (140 to 142) |
| `read` 1 byte through the queue | | 153 (152 to 154) | 156 (155 to 156) |
| pipe `write` + `read` through the queue (2 calls) | | 346 (344 to 348) | 347 (346 to 348) |

**CPU, idle.** `sleep 10` in a 1-CPU run, one run each: 0.08 s user with the
queue off, 0.24 s with it on (spinning about 50 µs before sleeping, on both
threads). So the queue costs about 1.6% of a core more when nothing happens.

**CPU, busy (calculated, not measured).** While a program makes queued calls,
two host threads spin: the vCPU's helper (the program, waiting in its line) and
the CPU's own thread (Linux). Two threads for 142 ns makes up to about 284 ns of
core time per `getppid`, against about 790 ns of one thread for the ordinary
trap: the trap's time is also CPU time (spent in macOS's hypervisor). A program
that makes calls only now and then pays the spinning instead: up to 50 µs per
thread after each call.

**What it does not show yet.** Stage 3: Redis and nginx through a changed C
library or `LD_PRELOAD`, requests per second and CPU, against giving nginx
another worker. Until then these are figures for one program in a loop.

# Stage 3: Redis and nginx

**Method.** `python3 -I tools/syscalls/qservers.py 3` (3 rounds, the
configurations alternating within each round), `linoxs-perf:1` (Debian 13),
4 CPUs, 4 GB. Server and load generator (`redis-benchmark -c 20`, `wrk -t1
-c32 -d5s`) run in the same VM. The server gets `tools/syscalls/qpreload.c` by
`LD_PRELOAD`: its `read`, `write`, `readv`, `writev`, `send*`, `recv*` (and
with "epoll" also `epoll_wait`) go through the queue. The load generator does
not. CPU is user+sys of the whole VM process from `getrusage`, less a run of
`true`, divided by the requests made. Mac: M4 Pro, macOS 26.7.3, a Time Machine
backup running (about 15% of a core). Raw: `servers.txt`.

| median of 3 | queue off | on, no preload | on, reads/writes queued | on, also epoll | off, nginx with 2 workers |
|---|---|---|---|---|---|
| Redis GET, req/s | 124,069 | 87,222 | 95,602 | 91,241 | |
| Redis GET, 16 at a time, req/s | 1,895,735 | 1,316,656 | 1,325,381 | 1,325,381 | |
| Redis, Mac CPU µs per request | 3.6 | 9.0 | 7.4 | 7.8 | |
| nginx 1 KB, kept connection, req/s | 98,662 | 67,010 | 79,552 | 78,106 | 152,319 |
| nginx 1 KB, new connection, req/s | 52,743 | 35,827 | 35,637 | 35,752 | 49,174 |
| nginx, Mac CPU µs per request | 26.3 | 75.0 | 67.2 | 67.6 | 27.8 |

**Reading.** With the queue mode on, everything is slower and uses about twice
the CPU. The calls that go through the queue are faster, which wins back some
of it (Redis 87k to 96k, nginx 67k to 80k), but never reaches "off". Two
reasons, both measured in stage 1: every call that does not use the queue pays
the hand-over between two threads (about 270 ns more), and that includes the
load generator, the accept and close of each connection, and `sendfile`; and
two threads spin for every program that runs. Giving nginx a second worker
instead, with the queue off, gives 152k requests/s at the same CPU per request.

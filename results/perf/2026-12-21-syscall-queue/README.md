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

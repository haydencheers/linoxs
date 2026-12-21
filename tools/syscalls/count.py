# SPDX-License-Identifier: GPL-2.0
"""count.py NAME COMMS: in the guest, trace for a moment and summarise the
system calls of the programs whose name is in COMMS (a,b): which, how long in
the kernel (mean; the trace counts whole microseconds), how often another
thread was ready to run on that CPU, and the part of the programs' CPU time
that leaving the VM and coming back takes, at CROSSING us a call."""
import collections, os, re, sys, time
CROSSING = .63	# docs/syscall-queue.md (a)
T = "/sys/kernel/tracing/"
def put(f, v):
    with open(T + f, "w") as x: x.write(v)
name, comms = sys.argv[1], tuple(sys.argv[2].split(","))
if not os.path.exists(T + "trace"): os.system("mount -t tracefs none /sys/kernel/tracing")
put("tracing_on", "0"); put("buffer_size_kb", "98304"); put("trace", "")
put("options/record-tgid", "0")
for e in "raw_syscalls/sys_enter", "raw_syscalls/sys_exit", "sched/sched_switch", "sched/sched_wakeup", "sched/sched_wakeup_new":
    put(f"events/{e}/enable", "1")
put("tracing_on", "1"); time.sleep(float(os.environ.get("SECONDS_TRACED", ".2"))); put("tracing_on", "0")
put("events/enable", "0")
lost = sum(int(re.search(r"overrun: (\d+)", open(f"{T}per_cpu/{c}/stats").read())[1]) for c in os.listdir(T + "per_cpu"))
NR = {}
for l in open("/t/unistd.txt"):
    n, nr = l.split(); NR[int(nr)] = n
line = re.compile(r"\s*(.{1,16})-(\d+)\s+\[(\d+)\] \S+\s+([\d.]+): (\w+): (.*)")
ready = collections.defaultdict(set)		# CPU -> threads that wait for it
start, calls, took, busy = {}, collections.Counter(), collections.defaultdict(list), collections.Counter()
on, cpu_time, threads = {}, 0., set()
first = last = None; slept = collections.Counter()
for l in open(T + "trace"):
    m = line.match(l)
    if not m: continue
    comm, pid, cpu, t, ev, rest = m[1].strip(), int(m[2]), int(m[3]), float(m[4]), m[5], m[6]
    first = first or t; last = t
    if ev == "sched_switch":
        s = re.search(r"prev_pid=(\d+) prev_prio=\d+ prev_state=(\S+) ==> next_comm=(.*) next_pid=(\d+)", rest)
        if cpu in on and on[cpu][1].startswith(comms): cpu_time += t - on[cpu][0]
        on[cpu] = t, s[3]
        for c in ready: ready[c].discard(int(s[4]))
        if s[2].startswith("R") and s[1] != "0": ready[cpu].add(int(s[1]))
        elif int(s[1]) in start: slept[int(s[1])] = 1		# it waits inside its call
    elif ev.startswith("sched_wakeup"):
        s = re.search(r" pid=(\d+) .*target_cpu=(\d+)", rest)
        for c in ready: ready[c].discard(int(s[1]))
        ready[int(s[2])].add(int(s[1]))
    elif comm.startswith(comms):
        nr = int(re.match(r"NR (-?\d+)", rest)[1])
        if ev == "sys_enter":
            start[pid] = (nr, t); slept.pop(pid, None)
            threads.add(pid); on.setdefault(cpu, (first, comm))
            calls[nr] += 1; busy[nr] += any(p != pid for p in ready[cpu])
        elif pid in start and start[pid][0] == nr:
            took[nr].append(((t - start.pop(pid)[1]) * 1e6, slept.pop(pid, 0)))
n = sum(calls.values()); d = (last or 0) - (first or 0)
if not n: sys.exit(f"{name}: no system calls of {comms} seen")
for t, c in on.values():
    if c.startswith(comms): cpu_time += last - t
waits = sum(s for v in took.values() for _, s in v); ends = sum(map(len, took.values()))
print(f"@ {name}: {n/d:,.0f} calls/s, {100*waits/ends:.0f}% wait, another thread ready at {100*sum(busy.values())/n:.0f}% of them; {len(threads)} threads use {cpu_time/d:.1f} CPUs, {100*n*CROSSING/1e6/cpu_time:.0f}% of that for crossing" + (f", {lost} events lost" if lost else ""))
for nr, k in calls.most_common(6):
    q = [x for x, s in took[nr] if not s]
    print(f"    {NR.get(nr, nr):14} {100*k/n:4.0f}%  {'%.2f us' % (sum(q)/len(q)) if q else '-':>8}  {100*sum(s for _, s in took[nr])/max(1, len(took[nr])):3.0f}% wait")

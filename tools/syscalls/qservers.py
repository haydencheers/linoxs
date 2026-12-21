#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""qservers.py ROUNDS: plan P.8 stage 3. Redis and nginx in linoxs-perf:1 on 4
CPUs, rounds alternating: queue off; queue on without the preload; queue on
with reads/writes queued; also epoll; and nginx with two workers, queue off.
Requests/s and the Mac's CPU time per request (user+sys of the whole VM, less a
run doing nothing). Needs build/qsc/qpreload.so (tools/syscalls/qpreload.c)."""
import os, re, resource, statistics, subprocess, sys, time
os.environ.setdefault('LINOXS_HOME', os.getcwd() + '/build/m6/store2')
rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 3
here = os.getcwd()
base = ['build/host/linoxs', 'run', '--no-net', '-m', '4G', '--cpus', '4', '-v', here + '/bench/perf/tests:/t:ro',
        '-v', here + '/build/qsc:/q', '-v', here + '/tools/syscalls:/s', 'linoxs-perf:1']
runs = [('off', 'none', 'redis'), ('on', 'none', 'redis'), ('on', 'rw', 'redis'), ('on', 'epoll', 'redis'),
        ('off', 'none', 'nginx'), ('on', 'none', 'nginx'), ('on', 'rw', 'nginx'), ('on', 'epoll', 'nginx'),
        ('off', 'none', 'nginx2')]
got = {}


def run(queue, args):
    env = dict(os.environ, LINOXS_QUEUE='1' if queue == 'on' else '0')
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    t = time.monotonic()
    p = subprocess.run(base + args, env=env, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=600)
    wall = time.monotonic() - t
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    cpu = after.ru_utime - before.ru_utime + after.ru_stime - before.ru_stime
    if p.returncode:
        sys.exit(f'{args}: exit {p.returncode}\n{p.stdout}{p.stderr}')
    return p.stdout, cpu, wall


for r in range(rounds):
    for q in 'off', 'on':
        _, cpu, wall = run(q, ['true'])
        got.setdefault(('idle', q, '', 'cpu_s'), []).append(cpu)
    for q, mode, server in runs:
        out, cpu, wall = run(q, ['bash', '/s/qservers.sh', mode, server])
        m = dict((k, float(v)) for k, v in re.findall(r'^M (\S+) (\S+)', out, re.M))
        if not any(k.endswith('_ok') for k in m):
            sys.exit(f'{q} {mode} {server}: wrong answer\n{out}')
        idle = statistics.median(got[('idle', q, '', 'cpu_s')])
        for k, v in m.items():
            if not k.endswith('_ok') and k != 'requests':
                got.setdefault((server, q, mode, k), []).append(v)
        got.setdefault((server, q, mode, 'cpu_us_per_request'), []).append((cpu - idle) / m['requests'] * 1e6)
        got.setdefault((server, q, mode, 'cpu_s'), []).append(cpu)
        got.setdefault((server, q, mode, 'wall_s'), []).append(wall)
        print(f'round {r + 1}: {server} queue {q} {mode}: {m} cpu {cpu:.2f} s wall {wall:.1f} s', flush=True)
print()
for k, v in got.items():
    print(f'{" ".join(x for x in k[:3] if x):22} {k[3]:26} {statistics.median(v):12.2f}  ({min(v):.2f} to {max(v):.2f}, n={len(v)})')

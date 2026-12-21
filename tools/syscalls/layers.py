#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""layers.py SC [ROUNDS]: where a system call's time goes (plan P.7). In turn: only
leaving the VM and coming back; a whole trap without Linux; real calls in linoxs
with 1 and 4 CPUs. SC: directory with `sc`, sc.c built static. Medians, lowest to
highest. Needs build/hvf-trap (spikes/hvf-trap/build.sh) and alpine:3."""
import os, re, statistics, subprocess, sys
os.environ.setdefault('LINOXS_HOME', os.getcwd() + '/build/m6/store2')
sc, rounds = os.path.abspath(sys.argv[1]), int(sys.argv[2]) if len(sys.argv) > 2 else 9
H, got = 'build/hvf-trap/hvf-trap', {}


def run(*a):
    p = subprocess.run(a, stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=120)
    if p.returncode:
        sys.exit(p.stdout + p.stderr)
    return p.stdout + p.stderr


def mean(text):  # the first: of the whole way
    return float(re.search(r'batch means ([0-9.]+) ns', text)[1])


for r in range(rounds):
    for name, a in (('leave the VM and return', ['--floor', '1000000']),
                    ('trap, all registers, no Linux', ['--bench', '--shim', 'framed-fp', 'build/guest/bench', '1000000'])):
        t = run(H, *a)
        got.setdefault(name, []).append(mean(t))
    for c in '1', '4':
        for l in run('build/host/linoxs', 'run', '--no-net', '--cpus', c, '-v', sc + ':/s', 'alpine:3', '/s/sc').splitlines():
            k, v = l.split()
            got.setdefault(f'{k}, {c} CPU', []).append(float(v))
for k, v in got.items():
    print(f'{k:34} {statistics.median(v):7.0f} ns  ({min(v):.0f} to {max(v):.0f})')

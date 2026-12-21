#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Does macOS keep memory for each Linux process (docs/upstream-bugs.md, 15)?

  tools/memory/kept-test.py

Counts macOS's own records of the kind that was lost, before and after 10,000
processes in a VM. LINOXS: the CLI (default build/host/linoxs). LINOXS_HOME
needs debian:13 (default build/m6/store2). Prints PASS or FAIL."""
import os, subprocess, sys
R = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
env = dict(os.environ); env.setdefault("LINOXS_HOME", R + "/build/m6/store2")
N = 10000
def records():
    for l in subprocess.run(["zprint"], capture_output=True, text=True).stdout.split("\n"):
        f = l.split()
        if f and f[0] == "data.kalloc.512": return int(f[6])
    sys.exit("FAIL: zprint shows no data.kalloc.512 (a newer macOS?)")
a = records()
r = subprocess.run([env.get("LINOXS", R + "/build/host/linoxs"), "run", "--cpus", "4", "debian:13", "sh", "-c",
                    f"i=0; while [ $i -lt {N} ]; do (:); i=$((i+1)); done"], stdin=subprocess.DEVNULL, env=env, timeout=120).returncode
lost = (records() - a) / N
ok = r == 0 and lost < .5		# 3.5 when kernel stacks were mapped executable
print(f"{'PASS' if ok else 'FAIL'}  exit status {r}; records kept for each process: {lost:.2f}")
sys.exit(not ok)

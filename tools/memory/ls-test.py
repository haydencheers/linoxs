#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""ls-test.py: the memory that linoxs ls shows for an environment is what its
machine takes of the Mac's (plan B.1c): each page once, as macOS's footprint
tool counts, and without what Linux has given back. LINOXS_HOME needs
debian:13 (default build/m6/store2). Prints PASS/FAIL, then PASS or FAIL."""
import json, os, re, subprocess, sys, time
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
X, E = os.environ.get("LINOXS", root + "/build/host/linoxs"), f"mem{os.getpid()}"
fails = 0

def L(*a):
    return subprocess.run([X, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=60)

def result(ok, what):
    global fails
    fails += not ok
    print("PASS " if ok else "FAIL ", what, flush=True)

def shown():
    return next(e["Memory"] for e in json.loads(L("ls", "--format", "json").stdout) if e["Name"] == E) / 2**20

def footprint(pid):
    n, unit = re.search(r"Footprint: ([\d.]+) (\w+)", subprocess.run(["footprint", str(pid)], capture_output=True, text=True).stdout).groups()
    return float(n) * {"KB": 1 / 1024, "MB": 1, "GB": 1024}[unit]

for mem in "2G", "768M":		# a part of the pages asked about, and all
    try:
        L("env", "new", E, "debian:13", "-m", mem)
        L("env", "start", E)
        disk = os.environ["LINOXS_HOME"] + f"/envs/{E}/disk.ext4"
        pid = subprocess.run(["lsof", "-t", disk], capture_output=True, text=True).stdout.split()[0]
        size = 1200 if mem == "2G" else 400
        idle = shown()
        # written, and read by several programs: mapped again and again
        L("env", "run", E, "sh", "-c", f"mount -o remount,size=90% /dev/shm; head -c {size}M /dev/urandom >/dev/shm/a; for i in 1 2 3; do cat /dev/shm/a >/dev/null; done")
        full, real = shown(), footprint(pid)
        result(idle + size * .9 < full < real * 1.05 and full > real * .85, f"{mem}: {idle:.0f} MB idle, {full:.0f} MB with {size} MB written; footprint says {real:.0f}")
        L("env", "pause", E); held = shown(); L("env", "unpause", E)
        result(abs(held - full) < 100, f"{mem}: paused, the same: {held:.0f} MB")
        L("env", "run", E, "rm", "/dev/shm/a")
        t = time.time()
        while (now := shown()) > idle + 200 and time.time() - t < 20:
            time.sleep(.5)
        result(now <= idle + 200, f"{mem}: given back when freed: {now:.0f} MB")
    finally:
        L("env", "stop", E); L("env", "rm", E)
print("FAIL" if fails else "PASS")
sys.exit(fails > 0)

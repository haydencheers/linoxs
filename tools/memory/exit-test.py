#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""exit-test.py [IMAGE]: memory that programs in the guest free goes back to
the Mac (plan B.1), and comes back unharmed when used again. IMAGE needs
python3 (default linoxs-perf:1). Prints PASS/FAIL, then PASS or FAIL."""
import os, re, signal, subprocess, sys, time
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
fails = 0

def result(ok, what):
    global fails
    fails += not ok
    print("PASS " if ok else "FAIL ", what, flush=True)

vm = subprocess.Popen([os.environ.get("LINOXS", root + "/build/host/linoxs"), "run", "-m", "4G", "-v", root + "/tools/memory:/n:ro",
                       sys.argv[1] if len(sys.argv) > 1 else "linoxs-perf:1", "python3", "/n/hog.py"],
                      stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

def ask(s):
    print(s, file=vm.stdin, flush=True)
    return vm.stdout.readline().strip()

def footprint():
    """What macOS counts as the VM's memory, in MB."""
    out = subprocess.run(["footprint", str(vm.pid)], capture_output=True, text=True).stdout
    n, unit = re.search(r"Footprint: ([\d.]+) (\w+)", out).groups()
    return float(n) * {"KB": 1 / 1024, "MB": 1, "GB": 1024}[unit]

def settles(want, limit):
    """Seconds until the footprint is below want, or None."""
    t = time.time()
    while time.time() - t < limit:
        if footprint() < want:
            return time.time() - t
        time.sleep(.5)
    return None

try:
    assert vm.stdout.readline().strip() == "ready"
    settles(150, 20)
    idle = footprint()
    first = float(ask("fill 2048").split()[1]); full = footprint()
    ask("free"); t = settles(idle + 200, 90); after = footprint()
    result(full > 2000 and t is not None, f"2 GB used and freed: {idle:.0f} MB, {full:.0f} MB, then {after:.0f} MB" + (f" within {t:.0f} s" if t is not None else ""))
    again = float(ask("fill 2048").split()[1]); full2 = footprint()
    result(full2 > 2000, f"used again it counts again: {full2:.0f} MB; writing 2 GB took {first:.2f} s the first time, {again:.2f} s now")
    ask("free"); ask("idle 0"); settles(idle + 200, 90)
    n, s1 = ask("cache").split()[1:]; s2 = ask("cache").split()[2]; time.sleep(8); full = footprint()
    result(full > int(n), f"the file cache stays by itself: {full:.0f} MB after reading {n} MB of files")
    os.kill(vm.pid, signal.SIGUSR1); t = settles(idle + 250, 60)	# as when macOS is short of memory
    result(t is not None, f"when the Mac is short of memory it goes: {footprint():.0f} MB" + (f" within {t:.0f} s" if t is not None else ""))
    s3 = ask("cache").split()[2]
    print(f"      reading the files took {s1} s at first, {s2} s from the cache, {s3} s after it went")
    ask("idle 10"); t = settles(idle + 250, 60)
    result(t is not None, f"and when the guest is idle: {footprint():.0f} MB" + (f" within {t:.0f} s of 10 idle seconds" if t is not None else ""))
    said = ask("stress 45")
    result(re.fullmatch(r"stress \d{3,} blocks, 0 bad", said) is not None, f"memory keeps its contents: {said}")
    # It goes back more slowly than above, as what is free lies scattered, and the
    # figure shown is the first below the limit: with 250 here it took up to 90 s.
    t = settles(idle + 350, 90)
    result(t is not None, f"after the stress: {footprint():.0f} MB")
finally:
    vm.stdin.close()
    try:
        vm.wait(20)
    except subprocess.TimeoutExpired:
        vm.kill()
print("FAIL" if fails else "PASS")
sys.exit(fails > 0)

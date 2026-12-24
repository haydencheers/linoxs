#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Does a machine survive the Mac's sleep (plan D.5)?

  tools/env/sleep-test.py [--now | --dry]

Starts a container and the environment `gpu` (as gpu-test.sh makes it), then
waits up to 15 minutes for the Mac to have slept 20 s or more. --now: puts
the Mac to sleep itself; someone has to wake it. --dry: no sleep, to try the
checks. Not in test-all.sh for that reason. Shows no windows. Prints
PASS/FAIL per check, then PASS or FAIL; exit status 1 on any failure."""
import os, re, socket, subprocess, sys, time

root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
os.environ["LINOXS_WINDOW_TEST"] = "/dev/null"
X, NAME, PORT = root + "/build/host/linoxs", f"sleep{os.getpid()}", 20000 + os.getpid() % 20000
mode = sys.argv[1] if len(sys.argv) > 1 else ""
fails, children = 0, []

def L(*a, t=60):
    try:
        r = subprocess.run([X, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=t)
        return (r.stdout + r.stderr).strip()
    except subprocess.TimeoutExpired:
        return f"no answer in {t} s"
def check(name, ok, got=""):
    global fails
    fails += not ok
    print(("PASS  " if ok else "FAIL  ") + name + (f": {got}" if got != "" else ""), flush=True)
def slept():	# seconds asleep since the Mac started: one clock counts them, one does not
    return time.clock_gettime(time.CLOCK_MONOTONIC_RAW) - time.clock_gettime(time.CLOCK_UPTIME_RAW)
def until(f, secs):
    end = time.time() + secs
    while not (r := f()) and time.time() < end:
        time.sleep(0.5)
    return r
def echo(s, word):
    try:
        s.sendall(word + b"\n")
        got = b""
        while not got.endswith(b"\n") and (b := s.recv(100)):
            got += b
        return got.strip() == word
    except OSError:
        return False
def dial():
    try:
        return socket.create_connection(("127.0.0.1", PORT), 10)
    except OSError:
        return None
def clock_off():
    a = time.time(); g = L("exec", NAME, "date", "+%s"); b = time.time()
    return max(a - 1 - int(g), int(g) - b, 0) if g.isdigit() else 1e9
def lines():
    w = L("exec", NAME, "cat", "/data/ticks").split()
    return [int(x) for x in w] if all(x.isdigit() for x in w) else []
def internet():
    return "yes" in L("exec", NAME, "sh", "-c", "nslookup registry-1.docker.io >/dev/null 2>&1 && nc -z -w 5 registry-1.docker.io 443 && echo yes")
def vulkan():
    return "Venus (Apple" in L("env", "run", "gpu", "sh", "-c", "vulkaninfo --summary 2>/dev/null | grep deviceName")

try:
    L("run", "-d", "--name", NAME, "-p", f"127.0.0.1:{PORT}:7", "-v", NAME + ":/data", "alpine:3.21", "sh", "-c",
      "nc -lk -p 7 -e cat & i=0; while :; do i=$((i + 1)); echo $i >>/data/ticks; sync; sleep 0.5; done")
    cube = subprocess.Popen([X, "gui", "-u", "root", "gpu", "vkcube", "--wsi", "wayland"], stdin=subprocess.DEVNULL,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    children.append(cube)
    s = until(dial, 20)
    if s:
        s.settimeout(20)
    ready = [("a connection", bool(s) and echo(s, b"one")), ("the internet", bool(until(internet, 20))),
             ("the clock", clock_off() < 1), ("the GPU", vulkan()), ("a window's program", cube.poll() is None)]
    for n, ok in ready:
        check("before: " + n, ok)
    before, count = slept(), len(lines())
    if fails:
        raise SystemExit
    if mode == "--dry":
        time.sleep(3)
    else:
        print("READY: put the Mac to sleep, and wake it after half a minute or more", flush=True)
        if mode == "--now":
            time.sleep(5)
            subprocess.run(["pmset", "sleepnow"], stdout=subprocess.DEVNULL)
        until(lambda: slept() - before >= 20, 900)
        check("the Mac slept", slept() - before >= 20, f"{slept() - before:.0f} s")
        if fails:
            raise SystemExit
    woke = time.time()
    check("the clock is right", bool(until(lambda: clock_off() < 2, 6)), f"after {time.time() - woke:.1f} s")
    check("a connection from before still works", echo(s, b"two"))
    n = dial()
    check("a new one too", bool(n) and echo(n, b"three"))
    check("the internet is back", bool(until(internet, 60)), f"after {time.time() - woke:.0f} s")
    check("the GPU", vulkan())
    check("the window's program still runs", cube.poll() is None)
    time.sleep(2)
    t = lines()
    check("the disk: written on, no line lost", len(t) > count and t == list(range(1, len(t) + 1)), f"{count} lines, then {len(t)}")
    bad = [l for m in (["exec", NAME], ["env", "run", "-u", "root", "gpu"]) for l in L(*m, "dmesg").splitlines()
           if re.search(r"I/O error|EXT4-fs error|stall|soft lockup|hung task|BUG:|Oops|panic", l)]
    check("nothing bad in the kernels' logs", not bad, "; ".join(bad[:3]))
    left = time.time()
    L("stop", NAME)
    check("and it stops", time.time() - left < 30, f"{time.time() - left:.1f} s")
finally:
    L("env", "stop", "gpu"); L("rm", "-f", NAME); L("volume", "rm", NAME)
    for c in children:
        c.terminate()
    print("FAIL" if fails else "PASS")
sys.exit(fails > 0)

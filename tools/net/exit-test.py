#!/usr/bin/env python3
"""exit-test.py [IMAGE]: the network between the Mac and a guest carries data
unharmed: published TCP and UDP ports, many connections at once, and outbound
connections from the guest. IMAGE needs python3 (default linoxs-perf:1).
Prints PASS/FAIL per check with the speed, then PASS or FAIL."""
import os, random, socket, subprocess, sys, threading, time
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
sys.path.insert(0, root + "/tools/net")
import importlib
g = importlib.import_module("guest-streams")
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
image = sys.argv[1] if len(sys.argv) > 1 else "linoxs-perf:1"
base = 25000 + os.getpid() % 5000 * 4
fails = 0

def result(ok, what):
    global fails
    fails += not ok
    print("PASS " if ok else "FAIL ", what, flush=True)

threading.Thread(target=g.serve, args=("127.0.0.1", base + 2), daemon=True).start()
vm = subprocess.Popen([os.environ.get("LINOXS", root + "/build/host/linoxs"), "run", "-m", "2G", "-p", f"{base}:9000", "-p", f"{base+1}:9001/udp",
                       "-v", root + "/tools/net:/n:ro", "--image", image, "python3", "/n/guest-streams.py", "10.0.2.2", str(base + 2)],
                      stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True)
try:
    got = []
    for _ in range(6):
        line = vm.stdout.readline().strip()
        got.append(line.endswith("OK"))
    result(all(got), f"outbound: {sum(got)} of 6 transfers arrive unharmed")
    for _ in range(200):
        try:
            s = socket.create_connection(("127.0.0.1", base), 5); s.settimeout(5); s.sendall(b"S 1 1\n")
            if s.recv(1):
                break
        except OSError:
            pass
        time.sleep(.05)

    def stream(op, n, seed, out, i):
        try:
            s = socket.create_connection(("127.0.0.1", base), 30); s.settimeout(60)
            s.sendall(b"%s %d %d\n" % (op, n, seed))
            if op == b"S":
                out[i] = g.check(s, n, seed) == b"OK\n"
            else:
                g.send(s, n, seed)
                out[i] = s.recv(10) == b"OK\n"
            s.close()
        except OSError as e:
            out[i] = False
    for op, name in ((b"S", "from the guest"), (b"R", "to the guest")):
        for k, each in ((1, 400_000_000), (16, 25_000_000), (64, 6_000_000)):
            out = [None] * k
            t = time.time()
            T = [threading.Thread(target=stream, args=(op, each, i, out, i)) for i in range(k)]
            [x.start() for x in T]; [x.join() for x in T]
            d = time.time() - t
            result(all(out), f"{name}, {k} at once: {sum(map(bool, out))} of {k} unharmed, {k*each*8/d/1e9:.1f} Gbit/s with checking")
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.settimeout(2); u.connect(("127.0.0.1", base + 1))
    u.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 18)
    for n in (1, 1472, 1473, 8192, 9000):
        d = random.randbytes(n)
        try:
            u.send(d); ok = u.recv(65535) == d
        except OSError as e:
            ok = False
        result(ok, f"UDP echo of {n} bytes")
finally:
    vm.kill(); vm.wait()
print("FAIL" if fails else "PASS")
sys.exit(bool(fails))

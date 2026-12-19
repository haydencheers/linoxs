#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""run.py [--check] [--rounds N] [--sides a,b] [--tests x,y] OUT.jsonl

Performance of the same image and the same tests under
  linoxs1       linoxs with 1 CPU
  linoxs4       linoxs with 4 CPUs
  container1    Apple container with 1 CPU
  container4    Apple container with 4 CPUs
  carrick       uses as many Mac threads as the program has
  linoxs        only if asked for: no --cpus option, for versions before M7
all with 4 GB of memory where it can be set.

Measuring runs one thing at a time, every round visits every side, and the
order of the sides rotates. --check runs the sides in parallel, once, to
prove that the tests work; its figures mean nothing.

OUT gets one JSON object per test run: side, test, round, metrics, error,
seconds, load average before. report.py makes the table."""
import argparse, concurrent.futures, json, os, re, shutil, signal, subprocess, sys, threading, time, uuid

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.chdir(ROOT)
T = ROOT + "/build/perf/t"
IMAGE = "linoxs-perf:1"
SIDES = ["linoxs1", "linoxs4", "container1", "container4", "carrick"]
GUEST = ["micro", "disk_image", "disk_mac", "tree", "netloop", "nginx", "apache", "java", "python", "node", "redis", "postgres", "build"]
TESTS = ["start"] + GUEST + ["netmac", "webmac"]
CARRICK = os.environ.get("CARRICK", ROOT + "/build/carrick/target/release/carrick")
LIMIT = 60
GUEST_PORT = 9000
os.environ.setdefault("LINOXS_HOME", ROOT + "/build/m6/store2")
lock = threading.Lock()


def prepare():
    """Compile the tests in the image, and the network client for the Mac."""
    shutil.copytree(ROOT + "/bench/perf/tests", T, dirs_exist_ok=True)
    os.makedirs(T + "/bin", exist_ok=True)
    subprocess.run(["container", "run", "--rm", "-v", T + ":/t", IMAGE, "sh", "-ec",
                    "cd /t; for f in *.c; do gcc -O2 -pthread -Wall -o bin/${f%.c} $f; done; javac -d bin *.java"],
                   check=True, stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["clang", "-O2", "-Wall", "-o", ROOT + "/build/perf/net-mac", T + "/net.c"], check=True)


def command(side, name, mac, port, args):
    vols = ["-v", T + ":/t:ro"] + (["-v", mac + ":/mac"] if mac else [])
    if side.startswith("linoxs"):	# linoxs4: --cpus 4; linoxs: no option, for versions without it
        return [os.environ.get("LINOXS", "build/host/linoxs"), "run", "-m", "4G",
                *(["--cpus", side[6:]] if side[6:] else []), *vols,
                *(["-p", f"127.0.0.1:{port}:9000"] if port else []), "--image", IMAGE, *args]
    if side == "carrick":
        return [CARRICK, "run", "--rm", "--name", name, *vols, IMAGE, *args]	# host networking: port 9000 is the Mac's
    return ["container", "run", "--rm", "--progress", "none", "--name", name, "-c", side[-1], "-m", "4G", *vols,
            *(["-p", f"127.0.0.1:{port}:9000"] if port else []), IMAGE, *args]


def stop(side, name, p):
    """End a run that is still going, and only that one."""
    if side.startswith("container"):
        subprocess.run(["container", "kill", name], capture_output=True)
    elif side == "carrick":
        subprocess.run([CARRICK, "kill", name], capture_output=True, timeout=20)
    if p.poll() is None:
        os.killpg(p.pid, signal.SIGTERM)
    try:
        p.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        os.killpg(p.pid, signal.SIGKILL)
        p.communicate()


def metrics(text):
    out = {}
    for l in text.splitlines():
        w = l.split()
        if len(w) == 5 and w[0] == "M":
            try:
                if float(w[2]) > 0:
                    out[w[1]] = [float(w[2]), w[3], w[4]]
            except ValueError:
                pass
    return out


def start(side, name, args, mac=None, port=None):
    return subprocess.Popen(command(side, name, mac, port, args), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, errors="replace", start_new_session=True)


def one(side, test):
    name = "linoxs-perf-" + uuid.uuid4().hex[:8]
    if test == "start":
        t = []
        for i in range(3):
            s = time.perf_counter()
            p = start(side, f"{name}-{i}", ["true"])
            try:
                _, err = p.communicate(timeout=60)
            except subprocess.TimeoutExpired:
                stop(side, f"{name}-{i}", p)
                return {}, "timeout"
            if p.returncode:
                return {}, err[-400:]
            t.append((time.perf_counter() - s) * 1e3)
        return {"start_true": [sorted(t)[1], "ms", "down"]}, None
    if test in ("netmac", "webmac"):
        port = GUEST_PORT if side == "carrick" else 20000 + (SIDES + ["linoxs"]).index(side) * 10 + (test == "webmac")
        p = start(side, name, ["bash", "/t/" + ("netserve.sh" if test == "netmac" else "webserve.sh")], port=port)
        try:
            if test == "netmac":
                r = subprocess.run([ROOT + "/build/perf/net-mac", "client", "net_mac", "127.0.0.1", str(port)],
                                   capture_output=True, text=True, timeout=LIMIT)
                return metrics(r.stdout), r.stderr[-400:] if r.returncode else None
            url = f"http://127.0.0.1:{port}/1k"
            for _ in range(400):
                if subprocess.run(["curl", "-sf", "-m", "2", "-o", "/dev/null", url]).returncode == 0:
                    break
                if p.poll() is not None:
                    return {}, "server ended: " + p.communicate()[1][-400:]
                time.sleep(0.05)
            out, err = {}, None
            for n, opt in (("web_mac_1k", ["-k", "-n", "20000"]), ("web_mac_1k_new_conn", ["-n", "1200"])):
                r = subprocess.run(["/usr/sbin/ab", "-q", "-c", "16", *opt, url], capture_output=True, text=True, timeout=LIMIT)
                v = re.search(r"Requests per second:\s+([\d.]+)", r.stdout)
                bad = re.search(r"(Failed requests|Non-2xx responses):\s+([1-9]\d*)", r.stdout)
                if r.returncode or not v or bad:
                    err = f"{n}: {r.stderr[-300:]} {bad and bad.group(0)}"
                else:
                    out[n] = [float(v.group(1)), "req/s", "up"]
            return out, err
        except subprocess.TimeoutExpired:
            return {}, "timeout"
        finally:
            stop(side, name, p)
    mac = None
    if test == "disk_mac":
        mac = f"{ROOT}/build/perf/mac-{name}"
        os.makedirs(mac)
        args = ["/t/bin/disk", "mac_dir", "/mac"]
    elif test == "disk_image":
        args = ["sh", "-c", "mkdir -p /var/bench && exec /t/bin/disk rootfs /var/bench"]
    elif test == "micro":
        args = ["/t/bin/micro"]
    else:
        args = ["bash", f"/t/{test}.sh"]
    p = start(side, name, args, mac=mac)
    try:
        out, err = p.communicate(timeout=LIMIT)
    except subprocess.TimeoutExpired as e:
        stop(side, name, p)
        o = e.stdout or ""
        return metrics(o.decode(errors="replace") if isinstance(o, bytes) else o), f"timeout after {LIMIT} s"
    bad = p.returncode != 0 or " failed: " in err or ": errors: " in err
    return metrics(out), (f"exit {p.returncode}: " + err[-400:]) if bad else None


def record(f, side, test, rnd):
    load, s = os.getloadavg()[0], time.time()
    try:
        m, err = one(side, test)
    except Exception as e:
        m, err = {}, repr(e)
    row = {"side": side, "test": test, "round": rnd, "metrics": m, "error": err, "seconds": round(time.time() - s, 1), "load": round(load, 2)}
    with lock:
        f.write(json.dumps(row) + "\n")
        f.flush()
        print(f"{rnd} {test:11} {side:11} {row['seconds']:6.1f}s {len(m):2} figures" + (f"  ERROR {err[:200]!r}" if err else ""), flush=True)
    return len(m)


a = argparse.ArgumentParser()
a.add_argument("--check", action="store_true")
a.add_argument("--rounds", type=int, default=5)
a.add_argument("--sides", default=",".join(SIDES))
a.add_argument("--tests", default=",".join(TESTS))
a.add_argument("out")
a = a.parse_args()
sides, tests = a.sides.split(","), a.tests.split(",")
prepare()
with open(a.out, "a") as f:
    if a.check:
        with concurrent.futures.ThreadPoolExecutor(len(sides)) as ex:
            list(ex.map(lambda s: [record(f, s, t, 0) for t in tests], sides))
    else:
        awake = subprocess.Popen(["caffeinate", "-i", "-w", str(os.getpid())])
        empty = {}	# failures without one figure; after two, stop trying
        for r in range(1, a.rounds + 1):
            for t in tests:
                for k in range(len(sides)):
                    s = sides[(k + r) % len(sides)]
                    if empty.get((s, t), 0) < 2 and not record(f, s, t, r):
                        empty[s, t] = empty.get((s, t), 0) + 1

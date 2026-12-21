#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""exit-test.py [IMAGE]: programs in the guest that watch a shared folder
notice what happens to it on the Mac (plan D.1). IMAGE needs python3
(default linoxs-perf:1). Prints PASS/FAIL per check, then PASS or FAIL."""
import os, queue, shutil, statistics, subprocess, sys, tempfile, threading, time
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
image = sys.argv[1] if len(sys.argv) > 1 else "linoxs-perf:1"
tmp = tempfile.mkdtemp(prefix="linoxs-watch."); d = tmp + "/d"; big = tmp + "/big"
fails = 0
ROUNDS = int(os.environ.get("ROUNDS", 5))

def result(ok, what):
    global fails
    fails += not ok
    print("PASS " if ok else "FAIL ", what, flush=True)

class Guest:
    def __init__(self, folder, watched="/d", lose=0):	# lose: all of every such batch of macOS's events
        self.p = subprocess.Popen([os.environ.get("LINOXS", root + "/build/host/linoxs"), "run", "-m", "1G", "--cpus", "4", "-v", folder + ":/d", "-v", root + "/tools/watch:/w:ro",
                                   image, "python3", "/w/guest.py", watched], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                                  env=dict(os.environ, LINOXS_WATCH_LOSE=str(lose)))
        self.q = queue.Queue(); threading.Thread(target=lambda: [self.q.put(l.rstrip()) for l in self.p.stdout] + [self.q.put(None)], daemon=True).start()
        self.ready = self.line(30)
    def line(self, t=10):
        try: return self.q.get(timeout=t)
        except queue.Empty: return None
    def say(self, s): print(s, file=self.p.stdin, flush=True)
    def ask(self, s):
        self.say(s); return self.line()
    def until_quiet(self, s=.7):
        self.say(f"quiet {s}"); out = []
        while (l := self.line(120)) not in ("quiet", None): out.append(l)
        return out
    def end(self):
        self.p.stdin.close()
        try: self.p.wait(15)
        except subprocess.TimeoutExpired: self.p.kill()

def put(p, s):
    with open(p, "w") as f: f.write(s)

def happens(name, act, want, never=()):
    act(); got = g.until_quiet()
    result(all(w in got for w in want) and not any(n in l for n in never for l in got), f"{name}: {', '.join(dict.fromkeys(got)) or 'nothing'}")

try:
    os.makedirs(d + "/sub"); put(d + "/a", "one"); put(d + "/lone", "x")
    g = Guest(d)
    time.sleep(.5); g.until_quiet()
    happens("a file written", lambda: put(d + "/a", "two"), ["MODIFY /d/a", "CLOSE_WRITE /d/a"], ["CREATE"])
    result(g.ask("read /d/a") == "text two", "and its new contents are there")
    g.until_quiet()
    def replace(): put(d + "/.a.swp", "three"); os.rename(d + "/.a.swp", d + "/a")
    happens("a file replaced, as editors save", replace, ["MOVED_TO /d/a"])
    happens("a new file", lambda: put(d + "/sub/new", "n"), ["CREATE /d/sub/new"])
    happens("the same file written again", lambda: put(d + "/sub/new", "nn"), ["MODIFY /d/sub/new"], ["CREATE"])
    happens("a file moved", lambda: os.rename(d + "/sub/new", d + "/moved"), ["MOVED_FROM /d/sub/new", "MOVED_TO /d/moved"])
    happens("a file removed", lambda: os.unlink(d + "/moved"), ["DELETE /d/moved"])
    happens("permissions changed", lambda: os.chmod(d + "/a", 0o600), ["ATTRIB /d/a"], ["MODIFY"])
    happens("a new directory", lambda: os.mkdir(d + "/dir2"), ["CREATE dir /d/dir2"])
    happens("a file in it", lambda: put(d + "/dir2/f", "f"), ["CREATE /d/dir2/f"])
    happens("a directory removed", lambda: shutil.rmtree(d + "/dir2"), ["DELETE dir /d/dir2"])
    # The guest's own changes: once, by Linux, and not a second time by macOS
    g.say("write /d/own text"); got = g.until_quiet(1.5)
    result(got.count("CREATE /d/own") == 1 and got.count("CLOSE_WRITE /d/own") == 1, f"the guest's own file is reported once: {', '.join(got)}")
    g.say("rm /d/own"); g.until_quiet()
    times = []
    for i in range(40):
        t = time.time(); put(d + "/a", f"v{i}")
        while "MODIFY /d/a" != g.line(5): pass
        times.append((time.time() - t) * 1000); time.sleep(.03 + .01 * (i % 7)); g.until_quiet(.1)
    result(max(times) < 1000, f"delay from the write to the event: median {statistics.median(times):.0f} ms, longest {max(times):.0f} ms")
    g.end()

    g = Guest(d, "-")	# one file watched, not its directory
    g.ask("watch /d/lone"); g.until_quiet()
    happens("a file watched by itself", lambda: put(d + "/lone", "y"), ["MODIFY /d/lone"])
    result(g.ask("read /d/lone") == "text y", "and its new contents are there")
    def replace(): put(d + "/t", "z"); os.rename(d + "/t", d + "/lone")
    happens("it is replaced", replace, ["DELETE_SELF /d/lone"])
    result(g.ask("read /d/lone") == "text z", "and the new file's contents are there")
    g.until_quiet(); seen = []	# 8 files: a size undone by an old look at the Mac shows in about half
    for i in range(8):
        log = f"log{i}"; put(f"{d}/{log}", ""); g.ask(f"watch /d/{log}"); g.say(f"append /d/{log} 2000")
        while not (l := g.line(60) or "bad timeout").startswith("bad"): pass
        seen.append(l[4:] if open(f"{d}/{log}").read() == "0123456789" * 2000 else l[4:] + " and lost data")
    result(seen == ["0"] * 8, f"the guest appends 2,000 times to 8 watched files that others look at: wrong sizes seen {', '.join(seen)}")
    g.end()

    for i in range(100):
        os.makedirs(f"{big}/{i:03}")
        for j in range(100): put(f"{big}/{i:03}/f{j}", "x")
    for lose in 0, 2:
        g = Guest(big, lose=lose); n, s = g.ready.split()[1:]
        if not lose: result(int(n) == 101, f"a tree of 10,000 files in 100 directories is watched within {float(s):.2f} s")
        g.until_quiet()
        lost = extra = told = 0; longest = 0
        for r in range(ROUNDS):
            t = time.time()
            for i in range(100):
                for j in range(20): put(f"{big}/{i:03}/f{j}", f"changed {lose}-{r}")
                put(f"{big}/{i:03}/new{lose}-{r}", "n")
            wrote = time.time() - t; got = g.until_quiet(1); longest = max(longest, time.time() - t - 1)
            seen = {l.split(" ")[-1] for l in got if l.startswith("MODIFY")}; new = [l.split(" ")[-1] for l in got if l.startswith("CREATE")]
            want = {f"/d/{i:03}/f{j}" for i in range(100) for j in range(20)}; made = {f"/d/{i:03}/new{lose}-{r}" for i in range(100)}
            if want - seen or made - set(new):	# late, or lost for good?
                late = g.until_quiet(10); came = {l.split(" ")[-1] for l in late if l.startswith(("MODIFY", "CREATE"))}
                left = sorted((want - seen | made - set(new)) - came)
                print(f"      round {r}: {len(want - seen)} + {len(made - set(new))} missing after 1 s of silence, {len(left)} of them still after 10 s more {left[:3]}; "
                      f"overflow {sum('OVERFLOW' in l for l in got + late)}; macOS {g.ask('lost')}", flush=True)
            if wrong := sorted(n for n in set(new) if n not in made or new.count(n) > 1):
                print(f"      round {r}: wrongly new: {len(wrong)} {wrong[:4]}, in order {[l for l in got if l.endswith(wrong[0])]}", flush=True)
            told += any(l.startswith("OVERFLOW") for l in got)
            lost += len(want - seen) + len(made - set(new)); extra += len(new) - len(set(new) & made)
        result(lost == 0 and extra == 0, ("macOS loses every second batch of events: " if lose else "") + f"{ROUNDS} times 2,000 files changed and 100 made in {wrote:.1f} s: {lost} not reported, {extra} wrongly new, all within {longest:.1f} s")
        if lose: result(told > 0, f"and programs hear that some were lost, as from Linux ({told} rounds; the kernel's log: {g.ask('lost')})")
        g.end()
finally:
    shutil.rmtree(tmp)
print("FAIL" if fails else "PASS")
sys.exit(fails > 0)

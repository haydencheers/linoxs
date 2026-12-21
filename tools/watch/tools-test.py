#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""tools-test.py: three common tools, each with its own file watcher, reload
when a file is saved on the Mac (plan D.1): node --watch, deno run --watch,
traefik's file provider. Each save is done in two ways: written in place, and
a new file renamed over the old. Node on Linux does not notice anything after
such a rename (the same in a plain Linux folder), so there it comes last. Prints the delay until the tool has reloaded."""
import os, queue, shutil, statistics, subprocess, sys, tempfile, threading, time
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
JS = 'console.log("version %s"); setInterval(() => {}, 1000);\n'
YML = "http:\n  routers:\n    r:\n      rule: Path(`/%s`)\n      service: s\n  services:\n    s:\n      loadBalancer:\n        servers:\n          - url: http://127.0.0.1:1\n"
TOOLS = [("node --watch", "node:22-alpine", "app.js", JS, "version %s", ["node", "--watch", "/d/app.js"]),
         ("deno run --watch", "denoland/deno:latest", "app.js", JS, "version %s", ["run", "--watch", "/d/app.js"]),
         ("traefik", "traefik:v3", "dyn.yml", YML, "/%s`", ["--providers.file.directory=/d", "--providers.file.watch=true", "--log.level=DEBUG", "--entrypoints.web.address=:80"])]
fails = 0
for name, image, file, text, shows, args in TOOLS:
    d = tempfile.mkdtemp(prefix="linoxs-tools."); path = d + "/" + file
    def put(p, v):
        with open(p, "w") as f: f.write(text % v)
    put(path, "v0")
    p = subprocess.Popen([root + "/build/host/linoxs", "run", "-m", "1G", "-v", d + ":/d", image, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
    q = queue.Queue(); threading.Thread(target=lambda p=p, q=q: [q.put(l) for l in p.stdout], daemon=True).start(); log = []
    def wait(v, t):
        end = time.time() + t
        while (left := end - time.time()) > 0:
            try: log.append(q.get(timeout=left))
            except queue.Empty: break
            if shows % v in log[-1]: return True
    ok = wait("v0", 60); time.sleep(2); took = {"in place": [], "replaced": []}
    for i in range(1, 11):
        if not ok: break
        replace = i == 10 if name.startswith("node") else i % 2
        how = "replaced" if replace else "in place"; v = f"v{i}x"; t = time.time()
        if replace: put(d + "/.tmp~", v); os.rename(d + "/.tmp~", path)
        else: put(path, v)
        ok = wait(v, 15); took[how].append((time.time() - t) * 1000); time.sleep(1.5)
    fails += not ok
    print("PASS " if ok else "FAIL ", name + ":", ", ".join(f"{k} {statistics.median(t):.0f} ms" for k, t in took.items() if t) if ok else "no reload\n" + "".join(log[-8:]), flush=True)
    p.terminate()
    try: p.wait(15)
    except subprocess.TimeoutExpired: p.kill()
    shutil.rmtree(d)
print("FAIL" if fails else "PASS"); sys.exit(fails > 0)

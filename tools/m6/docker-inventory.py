#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""docker-inventory.py: is docs/docker-cli.md complete and true (plan B.5a)?
Asks docker's own client (image docker:cli, run by linoxs) for all its
commands and options, and linoxs run whether it accepts each option.
Prints PASS/FAIL per check, then PASS or FAIL."""
import os, re, subprocess, sys
root = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
os.environ.setdefault("LINOXS_HOME", root + "/build/m6/store2")
linoxs = os.environ.get("LINOXS", root + "/build/host/linoxs")
ASK = r"""
subs() { docker "$@" --help 2>&1 | awk '/^[A-Z]/{f=/Commands:$/;next} f&&NF{sub(/\*/,"",$1);print $1}' | sort -u; }
ask() { echo "@@ $*"; docker "$@" --help 2>&1; }
docker --version
for c in $(subs); do ask $c; for s in $(subs $c); do ask $c $s; done; done
"""
fails = 0
def result(bad, what):
    global fails
    fails += bool(bad)
    print("FAIL " if bad else "PASS ", what + (": " + ", ".join(sorted(bad)) if bad else ""), flush=True)

out = subprocess.run([linoxs, "run", "--no-net", "--no-cwd", "docker:cli", "sh", "-c", ASK], stdin=subprocess.DEVNULL, capture_output=True, text=True).stdout
options, c = {}, None
for l in out.splitlines():
    if l.startswith("@@ "):
        c = l[3:]; options[c] = {}
    elif c and (m := re.match(r"\s+(?:-\w, )?--([a-z0-9][a-z0-9-]*)(?: (\S+(?: \S+)?))?(?:\s{2,}|$)", l)):
        options[c][m[1]] = bool(m[2])
print("      " + out.split("\n")[0], f"{len(options)} commands, {len(options.get('run', ()))} options of run")

doc = open(root + "/docs/docker-cli.md").read()
part = {s.split("\n")[0]: s for s in doc.split("\n## ")[1:]}
def rows(name):
    return [[x.strip() for x in l.strip("|").split("|")] for l in part[name].splitlines() if l.startswith("| `")]
said = {w: r[1] for r in rows("Commands") for w in re.findall(r"`([^`]+)`", r[0])}
def covered(c):
    w = c.split(" ")
    if c in said or w[0] in said: return True
    if w[0] in ("container", "image") and len(w) > 1:
        x = {"container ls": "ps", "image ls": "images", "image rm": "rmi"}.get(c, w[1])
        return x in said
    return c in ("container", "image", "system", "volume", "network")	# only their subcommands do anything
result({c for c in options if not covered(c)} or (set() if len(options) > 100 else {"docker gave no list"}), "every command of docker's is in the inventory")
result({w for w in said if w not in options}, "every command in the inventory is docker's")
result({r[1] for n in ("Commands", "Options of `run`") for r in rows(n)} - {"same", "differs", "no", "to do", "out"}, "every row says which it is")

run = {o: r for r in rows("Options of `run`") for o in re.findall(r"`--([^`]+)`", r[0])}
result(set(options["run"]) ^ set(run), "every option of run is there, and no other")
result(set(options["create"]) - set(run), "and those of create")
VALUE = {"health-interval": "1s", "health-timeout": "1s", "health-start-period": "1s", "health-start-interval": "1s", "health-retries": "3", "platform": "linux/arm64", "pull": "missing", "restart": "no", "add-host": "a:1.2.3.4", "network": "none", "mount": "type=tmpfs,dst=/x", "volume": "/tmp:/x",
         "cap-add": "ALL", "cap-drop": "ALL", "dns": "1.1.1.1", "pids-limit": "5", "security-opt": "no-new-privileges", "shm-size": "1m", "sysctl": "a=b", "ulimit": "core=0", "umask": "022", "cpu-quota": "50000", "cpu-period": "20000", "detach-keys": "ctrl-a", "stop-signal": "TERM", "stop-timeout": "5",
         "attach": "stdout", "ip": "10.89.1.5", "log-driver": "json-file", "log-opt": "max-size=1m", "mac-address": "02:42:ac:11:00:02"}
def accepted(o):
    a = [linoxs, "run", f"--{o}" + (f"={VALUE.get(o, 'x')}" if options["run"][o] else ""), "--help"]
    return subprocess.run(a, stdin=subprocess.DEVNULL, capture_output=True).returncode == 0
result({o for o in run if o in options["run"] and accepted(o) != (run[o][1] in ("same", "differs"))}, "linoxs run accepts and refuses them as it says")
for r in rows("Options of other commands that linoxs has"):
    for c in re.findall(r"`([^`]+)`", r[0]):
        result((set(options[c]) - {"help"}) ^ set(re.findall(r"`--([^`]+)`", " ".join(r[1:]))), f"options of {c}")
print("FAIL" if fails else "PASS"); sys.exit(fails > 0)

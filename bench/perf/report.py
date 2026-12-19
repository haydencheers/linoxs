#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""report.py RUNS.jsonl: Markdown tables of medians from run.py's output.

Each cell is the median of the rounds. "±" is half the distance between the
smallest and largest value as a share of the median, shown when over 10%.
The last columns compare linoxs with Apple container on as many CPUs, as
speed: 0.50x means linoxs does the work at half the speed."""
import collections, json, statistics, sys

ALL = [("linoxs", "linoxs"), ("linoxs1", "linoxs, 1 CPU"), ("linoxs4", "linoxs, 4 CPUs"), ("container1", "Apple, 1 CPU"), ("container4", "Apple, 4 CPUs"), ("carrick", "Carrick")]
# In runs made before tree.sh had pipefail, Carrick's tar crashed at once and
# the pipe hid it: those times measure nothing.
INVALID = {("carrick", "image_read_first"), ("carrick", "image_read_again")}
fig = collections.OrderedDict()
failed = collections.defaultdict(list)
loads, rows = [], 0
for line in open(sys.argv[1]):
    r = json.loads(line)
    rows += 1
    loads.append(r["load"])
    if r["error"]:
        failed[r["side"], r["test"]].append((r["round"], len(r["metrics"]), r["error"]))
    for name, (v, unit, better) in r["metrics"].items():
        if r["error"] and (r["side"], name) in INVALID:
            continue
        f = fig.setdefault(r["test"], collections.OrderedDict()).setdefault(name, {"unit": unit, "better": better, "v": collections.defaultdict(list)})
        f["v"][r["side"]].append(v)


used = {s for t in fig.values() for f in t.values() for s in f["v"]}
SIDES = [(s, t) for s, t in ALL if s in used]
PAIRS = [(a, b, n) for a, b, n in (("linoxs", "container1", "1 CPU"), ("linoxs1", "container1", "1 CPU"), ("linoxs4", "container4", "4 CPUs"))
         if a in used and b in used]


def show(v):
    return f"{v:,.0f}" if v >= 100 else f"{v:.3g}"


def cell(vs, scale):
    if not vs:
        return "–"
    m = statistics.median(vs)
    spread = (max(vs) - min(vs)) / 2 / m
    return show(m / scale) + (f" ±{spread:.0%}" if spread > 0.1 else "") + (f" ({len(vs)} runs)" if len(vs) < 5 else "")


print(f"{rows} test runs; load average before each: median {statistics.median(loads):.1f}, highest {max(loads):.1f}\n")
for test, names in fig.items():
    print(f"### {test}\n\n| Figure | Unit | Better |" + "".join(f" {t} |" for _, t in SIDES) + "".join(f" linoxs speed vs Apple, {n} |" for _, _, n in PAIRS))
    print("|---|---|---|" + "---:|" * (len(SIDES) + len(PAIRS)))
    for name, f in names.items():
        unit, scale = f["unit"], 1
        med = {s: statistics.median(v) for s, v in f["v"].items()}
        if unit == "us" and min(med.values()) >= 1000:
            unit, scale = "ms", 1000
        ratio = ""
        for a, b, _ in PAIRS:
            q = med[a] / med[b] if a in med and b in med else None
            ratio += " – |" if q is None else f" {q if f['better'] == 'up' else 1 / q:.2f}x |"
        print(f"| {name} | {unit} | {'higher' if f['better'] == 'up' else 'lower'} |"
              + "".join(f" {cell(f['v'].get(s), scale)} |" for s, _ in SIDES) + ratio)
    print()
print("### Failures\n")
for (side, test), l in failed.items():
    print(f"- {side} / {test}: {len(l)} failed (rounds {', '.join(str(x[0]) for x in l)}; {l[0][1]} figures before failing): `{l[0][2][-160:]!r}`")

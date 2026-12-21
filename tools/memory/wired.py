#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""wired.py COMMAND...: run it, and say how much more memory macOS has wired
(cannot page out) afterwards than before. Differences below about 100 MB are
noise. See docs/performance.md, "Memory that macOS keeps"."""
import re, statistics, subprocess, sys, time
def wired():
    a = []
    for _ in range(15):
        t = subprocess.run(["vm_stat"], capture_output=True, text=True).stdout
        a.append(int(re.search(r"wired down:\s+(\d+)", t)[1]) / 64)
        time.sleep(.1)
    return statistics.median(a)
a = wired(); r = subprocess.run(sys.argv[1:]).returncode; b = wired()
print(f"wired: {a:.0f} MB before, {b:.0f} after ({b-a:+.0f})", file=sys.stderr)
sys.exit(r)

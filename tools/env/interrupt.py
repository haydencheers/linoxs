#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""interrupt.py LINOXS ENVIRONMENT COUNT: ^C in `linoxs run ENVIRONMENT`, while it
runs, at any early moment: the program must end. 4 of 800 went on before
kill_group (guest/init/sessions.c)."""
import os, random, signal, subprocess, sys, time
from concurrent.futures import ThreadPoolExecutor
linoxs, env, count = sys.argv[1], sys.argv[2], int(sys.argv[3])
lost = []
# A shell's background jobs ignore ^C, and our children would too
signal.signal(signal.SIGINT, signal.default_int_handler)


def one(_):
    p = subprocess.Popen([linoxs, 'env', 'run', env, 'sleep', '60'], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, start_new_session=True)
    ms = random.uniform(4, 60)
    time.sleep(ms / 1000)
    os.killpg(p.pid, signal.SIGINT)
    try:
        p.wait(20)
    except subprocess.TimeoutExpired:
        lost.append('%.0f ms' % ms)
        p.kill()
        p.wait()


with ThreadPoolExecutor(8) as pool:
    list(pool.map(one, range(count)))
print(len(lost), 'lost', *lost)

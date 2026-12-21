#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""port-taken.py LINOXS COUNT: `run -d --rm` with a port of the Mac that is taken,
8 at a time. The machine's keeper then goes while the command still talks to it:
each must fail with 125, say why, and leave nothing. 24 of 400 were killed by
SIGPIPE before SO_NOSIGPIPE (cli/env.c). LINOXS_HOME needs alpine:3."""
import os, socket, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
linoxs, count = sys.argv[1], int(sys.argv[2])
s = socket.socket()
s.bind(('127.0.0.1', 0))
s.listen()
port = s.getsockname()[1]
wrong = []


def one(i):
    p = subprocess.run([linoxs, 'run', '-d', '--rm', '--name', f'pt{i}', '-p', f'{port}:80', 'alpine:3', 'sleep', '300'],
                       stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=90)
    if p.returncode != 125 or 'cannot listen' not in p.stderr:
        wrong.append((i, p.returncode, p.stderr[-200:]))


with ThreadPoolExecutor(8) as pool:
    list(pool.map(one, range(count)))
left = [d for d in os.listdir(os.environ['LINOXS_HOME'] + '/envs') if d.startswith('pt')]
for w in wrong[:5]:
    print(*w)
print(f'{len(wrong)} wrong, {len(left)} left')

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""split-test.py: a program that another started gets its own Mac app (W_SPLIT).

In the environment `split-gui` (Debian 13 with foot and thunar, made the first
time): `linoxs gui split-gui sh -c
'foot & sleep 5; thunar & wait'`. foot's window is in the first Mac process;
Thunar, which has its own .desktop entry, is held when it connects and taken on
by a second `linoxs gui`, as the app "Thunar File Manager". Closing either
first leaves the other running. With the Mac declining (tests without
LINOXS_SPLIT_TEST), Thunar's window is in the first process. GNOME Calculator
(GTK 4) with Mesa's drivers opens three connections as it tries its renderers:
all of them go to one second app, not three. PASS/FAIL."""
import os, subprocess, sys, tempfile, time

X = os.getcwd() + '/build/host/linoxs'
ENV = 'split-gui'
bad = 0


def check(what, ok, got=''):
    global bad
    print(('PASS  ' if ok else 'FAIL  ') + what + ('' if ok else f': {got}'), flush=True)
    bad += not ok


def inside():
    return subprocess.run([X, 'env', 'exec', ENV, 'sh', '-c', 'pgrep -x thunar >/dev/null && echo thunar; '
                           'pgrep -x foot >/dev/null && echo foot'], capture_output=True, text=True).stdout.split()


def session(split, second='thunar'):
    d = tempfile.mkdtemp(prefix='linoxs-split-')
    A, B = d + '/a', d + '/b'
    os.mkfifo(A)
    os.mkfifo(B)
    env = dict(os.environ, LINOXS_WINDOW_TEST=A, LINOXS_WINDOW_SCALE='2')
    if split:
        env['LINOXS_SPLIT_TEST'] = B
    p = subprocess.Popen([X, 'gui', ENV, 'sh', '-c', f'foot & sleep 5; {second} & wait'], stdin=subprocess.DEVNULL,
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env, text=True)
    fa = open(A, 'w')

    def a(c):
        try:
            fa.write(c + '\n')
            fa.flush()
        except BrokenPipeError:
            return 'gone'
        return p.stdout.readline().strip()
    if not split:
        for _ in range(60):
            w = a('windows')
            if 'Thunar' in w:
                break
            time.sleep(0.5)
        return p, a, None, w
    fb = open(B, 'w')		# once the second one is there
    n = [0]

    def b(c):
        try:
            fb.write(c + '\n')
            fb.flush()
        except BrokenPipeError:
            return 'gone'
        for _ in range(50):
            lines = open(B + '.out').read().splitlines()
            if len(lines) > n[0]:
                n[0] = len(lines)
                return lines[-1]
            time.sleep(0.1)
        return 'no answer'
    for _ in range(60):
        w = b('windows')
        if w.startswith('window'):
            break
        time.sleep(0.5)
    return p, a, b, w


if ENV not in subprocess.run([X, 'ls'], capture_output=True, text=True).stdout.split():
    r = subprocess.run([X, 'env', 'new', ENV, '--image', 'debian:13'], capture_output=True, text=True)
    r = r.returncode == 0 and subprocess.run([X, 'env', 'run', '-u', 'root', ENV, 'sh', '-c', 'apt-get update -qq && '
                                              'DEBIAN_FRONTEND=noninteractive apt-get install -y -qq foot thunar >/dev/null'],
                                             capture_output=True, text=True, stdin=subprocess.DEVNULL)
    check(f'{ENV} made, with foot and thunar', r and r.returncode == 0, r and r.stderr[-500:])
r = subprocess.run([X, 'env', 'run', '-u', 'root', ENV, 'sh', '-c', 'command -v gnome-calculator >/dev/null || '
                    '{ apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq gnome-calculator '
                    'libgl1-mesa-dri mesa-vulkan-drivers >/dev/null; }'], capture_output=True, text=True, stdin=subprocess.DEVNULL)
check('gnome-calculator and Mesa there', r.returncode == 0, r.stderr[-500:])
subprocess.run([X, 'env', 'exec', ENV, 'sh', '-c', 'pkill -x thunar; pkill -x foot'], capture_output=True)
for first in ('foot', 'thunar'):
    p, a, b, w = session(True)
    check(f'foot in the first process ({first} closed first)', a('windows').endswith('bar foot'))
    check('thunar in a second, its own', 'Thunar' in w, w)
    got = b('app')
    check('the second is the app "Thunar File Manager"', got.endswith('; Thunar File Manager'), got)
    if first == 'foot':
        a('close 0')
        check('the first ends', p.wait(30) == 0)
        time.sleep(2)
        check('thunar is still there, with its window', inside() == ['thunar'] and 'Thunar' in b('windows'), inside())
        b('close 0')
        time.sleep(3)
        check('closing it ends it', inside() == [] and b('windows') == 'gone', inside())
    else:
        b('close 0')
        time.sleep(3)
        check('closing thunar leaves foot', inside() == ['foot'] and a('windows').endswith('bar foot'), inside())
        a('close 0')
        check('the first ends', p.wait(30) == 0)
p, a, b, w = session(True, 'gnome-calculator')
time.sleep(3)
adopters = subprocess.run(['pgrep', '-f', f'LINOXS_ADOPT=.* {ENV} '], capture_output=True, text=True).stdout.split()
check('GTK 4: one second app for its connections', len(adopters) == 1, adopters)
check('GTK 4: its window in it', 'Calculator' in b('windows'), w)
b('close 0')
a('close 0')
try:
    p.wait(30)
except subprocess.TimeoutExpired:
    p.terminate()
subprocess.run([X, 'env', 'exec', ENV, 'sh', '-c', 'pkill -x gnome-calculator; pkill -x foot'], capture_output=True)
p, a, b, w = session(False)
check('declined: thunar in the first process', 'Thunar' in w and 'foot' in w, w)
a('close 0')
a('close 1')
try:
    p.wait(30)
except subprocess.TimeoutExpired:
    p.terminate()
subprocess.run([X, 'env', 'exec', ENV, 'sh', '-c', 'pkill -x thunar; pkill -x foot'], capture_output=True)
print('PASS' if not bad else 'FAIL')
sys.exit(1 if bad else 0)

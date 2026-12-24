#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""soak.py MINUTES [JOBS]: builds for a long time (plan D.5).

Compiles git (from Debian's source package) again and again in three places at
once: on an environment's disk, in a named volume and in a folder of the Mac's.
In every round each is paused for a while, and one of them in every third round
has its VM killed in the middle and is built again. All programs built must be
the same, byte for byte, as in the first round. Prints a line per round, with
the time, the memory and machines that linoxs has, and the Mac's wired memory.
LINOXS: the CLI to test. LINOXS_HOME needs gcc:14; the first run also the network, for the source.
Exit status 1 if anything differed or failed."""
import os
import random
import re
import signal
import subprocess
import sys
import tempfile
import time

root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
os.environ.setdefault('LINOXS_HOME', root + '/build/m6/store2')
HOME = os.environ['LINOXS_HOME']
X = os.environ.get('LINOXS', root + '/build/host/linoxs')
MINUTES = float(sys.argv[1]) if len(sys.argv) > 1 else 10
JOBS = int(sys.argv[2]) if len(sys.argv) > 2 else 3
NAMES = ['soak-disk', 'soak-volume', 'soak-mac']
MAC = tempfile.mkdtemp(prefix='linoxs-soak.')
bad = 0


def linoxs(*a, timeout=600):
    return subprocess.run([X, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=timeout)


def say(s):
    print(time.strftime('%H:%M:%S '), s, flush=True)


def wrong(s):
    global bad
    bad += 1
    say('FAIL  ' + s)


def vm(name):
    r = subprocess.run(['pgrep', '-f', 'linoxs-vm.*envs/%s/disk.ext4' % name], capture_output=True, text=True)
    return [int(p) for p in r.stdout.split()]


SETUP = '''set -e
[ -e /src/git/Makefile ] && exit
sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/*.sources
apt-get update -qq; mkdir -p /src; cd /src
apt-get source -qq --download-only git >/dev/null
mkdir git; tar xf git_*.orig.tar.xz -C git --strip-components=1'''
FLAGS = 'NO_CURL=1 NO_GETTEXT=1 NO_TCLTK=1 NO_PERL=1 NO_PYTHON=1 NO_EXPAT=1 NO_OPENSSL=1 CFLAGS=-O1'
BUILD = '''cd /work/git && make clean >/dev/null 2>&1; make -j%d %s git >/work/log 2>&1 || { tail -3 /work/log; exit 1; }
sha256sum git | cut -c1-16; ./git --version''' % (JOBS, FLAGS)

for n in NAMES:
    if not os.path.isdir(HOME + '/envs/' + n):
        o = {'soak-volume': ['-v', 'soak-work:/work'], 'soak-mac': ['-v', '/tmp:/unused']}.get(n, [])
        r = linoxs('env', 'new', n, '--image', 'gcc:14', '--cpus', str(JOBS), '-m', '3g', *o)
        r.returncode and sys.exit(r.stderr)
    r = linoxs('env', 'run', n, 'sh', '-c', SETUP, timeout=900)
    r.returncode and sys.exit(r.stderr[-2000:])
    linoxs('env', 'stop', n)


def start(n):
    return linoxs('env', 'start', *(['-v', MAC + ':/work'] if n == 'soak-mac' else []), n)


for n in NAMES:
    r = start(n)
    r.returncode and sys.exit(r.stderr)
    r = linoxs('env', 'run', n, 'sh', '-c', 'mkdir -p /work; [ -e /work/git/Makefile ] || cp -r /src/git /work/')
    r.returncode and sys.exit(r.stderr)

want, rounds, t0 = None, 0, time.time()
random.seed(1)
while time.time() - t0 < MINUTES * 60:
    rounds += 1
    began = time.time()
    run = {n: subprocess.Popen([X, 'env', 'run', n, 'sh', '-c', BUILD], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True) for n in NAMES}
    # each is held for a moment while it compiles
    for n in NAMES:
        time.sleep(random.uniform(0.5, 4))
        if run[n].poll() is not None:
            continue
        r = linoxs('env', 'pause', n)
        time.sleep(random.uniform(0.2, 3))
        u = linoxs('env', 'unpause', n)
        if r.returncode or u.returncode:
            wrong('pause of %s: %s%s' % (n, r.stderr, u.stderr))
    killed = None
    if rounds % 3 == 0:
        killed = NAMES[rounds // 3 % 3]
        time.sleep(random.uniform(0, 5))
        for p in vm(killed):
            os.kill(p, signal.SIGKILL)
    for n in NAMES:
        try:
            out = run[n].communicate(timeout=1800)[0].split('\n')
        except subprocess.TimeoutExpired:
            wrong('%s: the build hangs' % n)
            sys.exit(1)
        if n == killed and run[n].returncode:
            r = start(n)
            if r.returncode:
                wrong('%s: does not start after its VM was killed: %s' % (n, r.stderr))
                continue
            r = linoxs('env', 'run', n, 'sh', '-c', BUILD, timeout=1800)
            out = (r.stdout + r.stderr).split('\n')
        got = out[0]
        want = want or got
        if got != want or not re.fullmatch('[0-9a-f]{16}', got):
            wrong('%s: built %s, want %s; %s' % (n, ' '.join(out)[:400], want, killed or ''))
        e = linoxs('env', 'run', n, 'dmesg').stdout
        for l in e.splitlines():
            if re.search(r'EXT4-fs error|BUG|WARNING|Oops|hung task|I/O error|Out of memory', l):
                wrong('%s: the kernel says: %s' % (n, l))
    ls = [l.split() for l in linoxs('ls').stdout.splitlines() if l.startswith('soak-')]
    procs = subprocess.run("pgrep -f 'envs/soak-[a-z]*/disk.ext4' | wc -l; vm_stat | awk '/wired/ {print $4 * 16 / 1024}'",
                           shell=True, capture_output=True, text=True).stdout.split()
    say('round %d: %d s%s; memory %s; %s machines; wired %.0f MB' % (
        rounds, time.time() - began, ', killed ' + killed if killed else '', ' '.join(l[-2] for l in ls), procs[0], float(procs[1])))
linoxs('env', 'stop', *NAMES)
say('%d rounds, %d builds, %d wrong' % (rounds, rounds * 3, bad))
print('FAIL' if bad else 'PASS')
sys.exit(bad > 0)

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Ports forwarded by themselves (plan R.2).

A program in an environment that listens on a TCP port is reachable on the
Mac's localhost, without -p: on all addresses, on 127.0.0.1 only, on ::1
only. When it stops, the Mac's port goes too. A container's are not
forwarded (as docker's). The environment "auto-ports" (Alpine with Python) is
made the first time and kept in the test store.

  LINOXS_HOME=STORE tools/net/auto-ports-test.py
"""
import os, socket, subprocess, sys, time, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
NAME = 'auto-ports'
failed = 0


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)), flush=True)


def linoxs(*a, **k):
    return subprocess.run([LINOXS, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, **k)


def get(port, seconds=10):
    end = time.time() + seconds
    while True:
        try:
            return urllib.request.urlopen('http://127.0.0.1:%d/' % port, timeout=2).read().decode()
        except Exception as e:
            if time.time() > end:
                return 'error: %s' % e
            time.sleep(0.25)


def closed(port, seconds=10):
    end = time.time() + seconds
    while time.time() < end:
        s = socket.socket()
        s.settimeout(1)
        try:
            s.connect(('127.0.0.1', port))
        except OSError:
            return True
        finally:
            s.close()
        time.sleep(0.25)
    return False


def serve(port, bind, text):
    """A server in the environment, until it is ended"""
    script = ('mkdir -p /srv/%d && echo %s >/srv/%d/index.html && cd /srv/%d && '
              'exec python3 -m http.server --bind %s %d' % (port, text, port, port, bind, port))
    return subprocess.Popen([LINOXS, 'env', 'exec', NAME, 'sh', '-c', script], stdin=subprocess.DEVNULL,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    if NAME not in linoxs('ls').stdout.split():
        print('making the environment (once)', flush=True)
        r = linoxs('env', 'new', NAME, '--image', 'alpine:3.21')
        if r.returncode or linoxs('env', 'run', NAME, 'apk', 'add', '-q', 'python3').returncode:
            sys.exit('cannot make the environment: ' + r.stderr)
    linoxs('env', 'stop', NAME)
    linoxs('env', 'start', NAME)

    servers = []
    for port, bind, text in ((18080, '0.0.0.0', 'everywhere'), (18081, '127.0.0.1', 'loopback'),
                             (18082, '::1', 'loopback6')):
        t = time.time()
        servers.append(serve(port, bind, text))
        got = get(port).strip()
        check('a server on %s:%d is on the Mac\'s localhost (%.1f s)' % (bind, port, time.time() - t),
              got == text, got)

    a = linoxs('env', 'port', NAME).stdout
    check('linoxs port shows them', all('%d/tcp -> 127.0.0.1:%d' % (p, p) in a for p in (18080, 18081, 18082)), a)

    for s in servers:
        s.terminate()
    linoxs('env', 'exec', NAME, 'pkill', '-f', 'http.server')
    check('when the program ends, the port goes from the Mac', all(closed(p) for p in (18080, 18081, 18082)))
    time.sleep(1.5)
    a = linoxs('env', 'port', NAME).stdout
    check('and from linoxs port', '1808' not in a, a)

    # A port the Mac has already: nothing breaks, the rest still works
    mac = socket.socket()
    mac.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    mac.bind(('127.0.0.1', 18083))
    mac.listen(1)
    s1, s2 = serve(18083, '0.0.0.0', 'taken'), serve(18084, '0.0.0.0', 'free')
    got = get(18084).strip()
    check('a port that the Mac has taken is left alone; others still come', got == 'free', got)
    mac.close()
    s1.terminate()
    s2.terminate()
    linoxs('env', 'exec', NAME, 'pkill', '-f', 'http.server')

    # A container: only with -p
    linoxs('rm', '-f', 'auto-ports-c')
    r = linoxs('run', '-d', '--name', 'auto-ports-c', 'alpine:3.21', 'nc', '-lk', '-p', '18085', '-e', 'echo', 'c')
    time.sleep(4)
    up = 'Up' in linoxs('ps', '--format', '{{.Names}} {{.Status}}').stdout
    check("a container's port is not forwarded by itself", r.returncode == 0 and up and closed(18085, 2), r.stderr)
    linoxs('rm', '-f', 'auto-ports-c')

    # Without it
    linoxs('env', 'stop', NAME)
    env = dict(os.environ, LINOXS_AUTO_PORTS='0')
    subprocess.run([LINOXS, 'env', 'start', NAME], env=env, capture_output=True)
    s = serve(18086, '0.0.0.0', 'off')
    time.sleep(4)
    check('LINOXS_AUTO_PORTS=0: none', closed(18086, 2))
    s.terminate()
    linoxs('env', 'stop', NAME)
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

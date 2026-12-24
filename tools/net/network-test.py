#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""User-defined networks (plan R.3): linoxs network, --network, by name.

  LINOXS_HOME=STORE tools/net/network-test.py

Uses alpine:3.21 (busybox nc), networks n-*, containers n-* and an
environment n-env, all removed at the end.
"""
import json, os, re, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
HOME = os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs'))
failed = 0


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)), flush=True)


def linoxs(*a):
    return subprocess.run([LINOXS, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True)


def members(net):
    try:
        return open(os.path.join(HOME, 'networks', net, 'members')).read()
    except OSError:
        return ''


def server(name, net, reply, *extra):
    return linoxs('run', '-d', '--name', name, '--network', net, *extra, 'alpine:3.21',
                  'nc', '-lk', '-p', '80', '-e', 'echo', reply)


def clean():
    for c in ('n-web', 'n-db', 'n-late', 'n-later', 'n-cli', 'n-big', 'n-web2'):
        linoxs('rm', '-f', c)
    linoxs('env', 'rm', '-f', 'n-env')
    for n in ('n-one', 'n-two', 'n-sub', 'n-empty'):
        linoxs('network', 'rm', n)


def main():
    clean()
    r = linoxs('network', 'create', 'n-one')
    check('network create prints an id', r.returncode == 0 and re.fullmatch(r'[0-9a-f]{64}\n', r.stdout), r.stdout + r.stderr)
    check('the same name again is refused', linoxs('network', 'create', 'n-one').returncode != 0)
    r = linoxs('network', 'create', '--subnet', '10.77.5.0/24', 'n-sub')
    check('--subnet', r.returncode == 0 and '10.77.5.0/24' in linoxs('network', 'inspect', 'n-sub').stdout, r.stderr)
    ls = linoxs('network', 'ls').stdout
    check('network ls', all(n in ls for n in ('bridge', 'none', 'n-one', 'n-sub')), ls)
    r = linoxs('run', '--rm', '--network', 'n-nothing', 'alpine:3.21', 'true')
    check('an unknown network is refused', r.returncode != 0 and 'not found' in r.stderr, r.stderr)

    server('n-web', 'n-one', 'from-web', '--network-alias', 'www')
    server('n-db', 'n-one', 'from-db')
    r = linoxs('run', '--rm', '--network', 'n-one', 'alpine:3.21', 'sh', '-c',
               'nc -w 3 n-web 80; nc -w 3 www 80; nc -w 3 n-db 80; nc -w 2 nosuch 80 || echo none')
    check('by name and alias, from a throwaway run', r.stdout.split() == ['from-web', 'from-web', 'from-db', 'none'], r.stdout + r.stderr)
    check('the throwaway run has left the network', 'run-' not in members('n-one'), members('n-one'))
    r = linoxs('exec', 'n-db', 'nc', '-w', '3', 'n-web', '80')
    check('from one container to another', r.stdout.strip() == 'from-web', r.stdout + r.stderr)

    # one that comes later is found by those already running
    server('n-late', 'n-one', 'from-late')
    time.sleep(1)
    r = linoxs('exec', 'n-web', 'nc', '-w', '3', 'n-late', '80')
    check('a container that joins later is found at once', r.stdout.strip() == 'from-late', r.stdout + r.stderr)

    i = json.loads(linoxs('network', 'inspect', 'n-one').stdout)[0]
    names = sorted(c['Name'] for c in i['Containers'].values())
    check('network inspect lists them', names == ['n-db', 'n-late', 'n-web'] and
          any(c['Aliases'] == ['www'] for c in i['Containers'].values()), i['Containers'])
    ci = json.loads(linoxs('inspect', 'n-web').stdout)[0]
    check('inspect shows its address in the network', 'n-one' in ci['NetworkSettings']['Networks'] and
          ci['NetworkSettings']['Networks']['n-one']['IPAddress'].startswith('10.89.'), ci['NetworkSettings']['Networks'])

    # an environment too
    r = linoxs('env', 'new', 'n-env', '--image', 'alpine:3.21', '--network', 'n-one')
    r = linoxs('env', 'run', 'n-env', 'nc', '-w', '3', 'n-web', '80')
    check('an environment on the network reaches a container', r.stdout.strip() == 'from-web', r.stdout + r.stderr)

    # the same address at each start
    a = [l for l in members('n-one').splitlines() if ' n-web' in l]
    linoxs('stop', 'n-web')
    linoxs('start', 'n-web')
    b = [l for l in members('n-one').splitlines() if ' n-web' in l]
    for _ in range(50):     # its server may not listen yet, under load
        r = linoxs('exec', 'n-db', 'nc', '-w', '3', 'n-web', '80')
        if r.stdout.strip() == 'from-web':
            break
        time.sleep(0.2)
    check('the same address after a stop and start', a == b and r.stdout.strip() == 'from-web', (a, b, r.stdout))

    # a stopped member: no answer, no wait
    linoxs('stop', 'n-late')
    t = time.time()
    r = linoxs('exec', 'n-web', 'nc', '-w', '5', 'n-late', '80')
    check('a stopped member is not reachable (%.1f s)' % (time.time() - t), r.returncode != 0 and not r.stdout.strip(), r.stdout)

    # connect, disconnect, rename
    linoxs('network', 'create', 'n-two')
    linoxs('create', '--name', 'n-later', 'alpine:3.21', 'nc', '-lk', '-p', '80', '-e', 'echo', 'from-later')
    r = linoxs('network', 'connect', '--alias', 'lat', 'n-two', 'n-later')
    linoxs('start', 'n-later')
    r2 = linoxs('run', '--rm', '--network', 'n-two', 'alpine:3.21', 'nc', '-w', '3', 'lat', '80')
    check('network connect, with an alias', r.returncode == 0 and r2.stdout.strip() == 'from-later', r.stderr + r2.stdout + r2.stderr)
    r = linoxs('exec', 'n-later', 'nc', '-w', '2', 'n-web', '80')
    check('networks are apart', not r.stdout.strip(), r.stdout)
    linoxs('stop', 'n-later')
    r = linoxs('rename', 'n-later', 'n-renamed')
    check('rename renames the member', ' n-renamed ' in members('n-two') and 'n-later' not in members('n-two'), members('n-two'))
    linoxs('rename', 'n-renamed', 'n-later')
    r = linoxs('network', 'disconnect', 'n-two', 'n-later')
    check('network disconnect', r.returncode == 0 and 'n-later' not in members('n-two') and
          '--network' not in open(os.path.join(HOME, 'envs', 'n-later', 'options')).read(), r.stderr)

    r = linoxs('network', 'rm', 'n-one')
    check('network rm is refused while members run', r.returncode != 0 and 'active' in r.stderr, r.stderr)
    linoxs('rm', '-f', 'n-db')
    check('rm leaves the network', ' n-db' not in members('n-one'), members('n-one'))
    r = linoxs('run', '--rm', '--network', 'n-one', '--network', 'none', 'alpine:3.21', 'true')
    check('--network NAME with none is refused', r.returncode != 0, r.stderr)

    # speed between two containers (measured here, reported)
    linoxs('run', '-d', '--name', 'n-big', '--network', 'n-one', 'alpine:3.21', 'sh', '-c',
           'while :; do nc -l -p 9000 >/dev/null; done')
    time.sleep(1)
    linoxs('exec', 'n-web', 'true')
    for mib in (100, 2000):		# the first: the cost of exec itself
        t = time.time()
        r = linoxs('exec', 'n-web', 'sh', '-c', 'dd if=/dev/zero bs=1M count=%d 2>/dev/null | nc n-big 9000' % mib)
        took = time.time() - t
        if mib == 100:
            small = took
    gbit = 8 * 1900 * 1.048576 / 1000 / (took - small)
    print('     from one container to another: 1900 MiB in %.2f s more than 100 MiB, %.2f Gbit/s' % (took - small, gbit))
    check('data goes between containers', r.returncode == 0 and took > small, (r.returncode, r.stderr))

    linoxs('network', 'create', 'n-empty')
    r = linoxs('network', 'prune', '-f')
    check('network prune removes those with no members', 'n-empty' in r.stdout and 'n-one' not in r.stdout, r.stdout)

    clean()
    check('all gone', not any(n in linoxs('network', 'ls').stdout for n in ('n-one', 'n-two', 'n-sub')))
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

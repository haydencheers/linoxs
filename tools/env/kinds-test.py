#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Every command against every kind of thing (decision 0028).

A bare docker verb works on a container and refuses an environment; the same
verb after `env` does the reverse; and what is refused is left as it was.

  LINOXS_HOME=STORE tools/env/kinds-test.py [-v]

Environments, containers and a Compose project kinds-PID-* are made and
removed.
"""
import json, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
D = os.path.realpath(tempfile.mkdtemp(prefix='linoxs-kinds-'))
P = 'kinds-%d' % os.getpid()
E, E2, C, C2, NONE = (P + k for k in ('-env', '-env2', '-con', '-con2', '-none'))
passed = failed = 0


def linoxs(*a):
    try:
        return subprocess.run([LINOXS, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=300, cwd=D)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(a, -1, '', 'timed out')


def check(what, ok, detail=''):
    global passed, failed
    if ok:
        passed += 1
        if '-v' in sys.argv:
            print('PASS  ' + what)
    else:
        failed += 1
        print('FAIL  %s: %s' % (what, detail))


def state(name):
    """What a command could have changed; None: there is no such thing"""
    for words in (['inspect'], ['env', 'inspect']):
        r = linoxs(*words, name)
        if r.returncode == 0:
            x = json.loads(r.stdout)[0]
            return (x['State']['Status'], x['HostConfig']['Memory'], x['Id'])
    return None


def put(name, want):
    """NAME in state WANT: running, stopped or paused; made if not there"""
    env = name.startswith(P + '-env')
    k = ['env'] if env else []
    s = state(name)
    if s is None:
        r = linoxs('env', 'new', name, 'alpine:3') if env else \
            linoxs('create', '--name', name, 'alpine:3', 'sleep', '1000')
        assert r.returncode == 0, r.stderr
        s = state(name)
    if s[0] == 'paused' and want != 'paused':
        linoxs(*k, 'unpause', name)
    if want == 'stopped':
        if s[0] in ('running', 'paused'):
            linoxs(*k, 'stop', '-t', '1', name)
    else:
        linoxs(*k, 'start', name)
        if want == 'paused':
            linoxs(*k, 'pause', name)


# verb: the state it needs, and its words for NAME
VERBS = {
    'start':   ('stopped', lambda n: ['start', n]),
    'stop':    ('running', lambda n: ['stop', '-t', '1', n]),
    'restart': ('running', lambda n: ['restart', '-t', '1', n]),
    'update':  ('stopped', lambda n: ['update', '-m', '1G', n]),
    'inspect': ('stopped', lambda n: ['inspect', n]),
    'cp':      ('stopped', lambda n: ['cp', D + '/file', n + ':/root/file']),
    'share':   ('running', lambda n: ['share', n, D + '/dir']),
    'exec':    ('running', lambda n: ['exec', n, 'true']),
    'rename':  ('stopped', lambda n: ['rename', n, n + '-r']),
    'export':  ('stopped', lambda n: ['export', '-o', D + '/' + n + '.tar', n]),
    'diff':    ('stopped', lambda n: ['diff', n]),
    'top':     ('running', lambda n: ['top', n]),
    'stats':   ('running', lambda n: ['stats', '--no-stream', n]),
    'pause':   ('running', lambda n: ['pause', n]),
    'unpause': ('paused', lambda n: ['unpause', n]),
    'port':    ('running', lambda n: ['port', n]),
    'rm':      ('stopped', lambda n: ['rm', '-f', n]),
}
# docker's alone, with what each says of an environment
ONLY_BARE = {
    'logs':   (['logs'], 'is an environment'),
    'kill':   (['kill'], 'env stop'),
    'wait':   (['wait'], 'no such container'),
    'attach': (['attach'], 'not running'),
}


def refused(what, words, names, hint):
    before = [state(n) for n in names]
    r = linoxs(*words)
    check('%s: refused' % what, r.returncode != 0 and hint in r.stderr,
          (r.returncode, r.stdout[-200:], r.stderr[-300:]))
    after = [state(n) for n in names]
    check('%s: nothing changed' % what, before == after, (before, after))


def works(what, words):
    r = linoxs(*words)
    check('%s: works' % what, r.returncode == 0, (r.returncode, r.stderr[-300:]))


def matrix():
    for verb, (need, words) in VERBS.items():
        put(E, need)
        put(C, need)
        # the wrong kind first, while the state is the one the verb acts on
        refused('%s ENV' % verb, words(E), [E], '%s is an environment: linoxs env %s' % (E, verb)
                if verb != 'inspect' else 'linoxs env inspect')
        refused('env %s CONTAINER' % verb, ['env'] + words(C), [C],
                '%s is a container' % C if verb != 'inspect' else 'no such')
        refused('%s NOTHING' % verb, words(NONE), [E, C], '') if verb != 'rm' else None
        refused('env %s NOTHING' % verb, ['env'] + words(NONE), [E, C], '') if verb != 'rm' else None
        works('%s CONTAINER' % verb, words(C))
        works('env %s ENV' % verb, ['env'] + words(E))
        if verb == 'rename':
            linoxs('rename', C + '-r', C)
            linoxs('env', 'rename', E + '-r', E)
        if verb == 'rm':
            check('rm removed the container', state(C) is None, state(C))
            check('env rm removed the environment', state(E) is None, state(E))

    put(E, 'running')
    put(C, 'running')
    for verb, (words, hint) in ONLY_BARE.items():
        refused('%s ENV' % verb, words + [E], [E], hint)
        r = linoxs('env', *words, E)
        check('env %s is not a command' % verb, r.returncode != 0 and 'not one of its commands' in r.stderr, r.stderr)
    works('logs CONTAINER', ['logs', C])


def lists():
    """Several names at once: one of the wrong kind refuses them all"""
    for verb in ('rm', 'stop', 'start', 'restart', 'update', 'pause', 'unpause'):
        need, words = VERBS[verb]
        for first, second, pre, hint in ((C, E, [], '%s is an environment' % E),
                                         (E, C, [], '%s is an environment' % E),
                                         (E, C, ['env'], '%s is a container' % C),
                                         (C, E, ['env'], '%s is a container' % C)):
            put(E, need)
            put(C, need)
            refused('%s%s %s' % ('env ' if pre else '', verb, 'CONTAINER ENV' if first == C else 'ENV CONTAINER'),
                    pre + words(first) + [second], [E, C], hint)


def ids():
    """A container by the start of its ID"""
    put(C, 'stopped')
    i = state(C)[2][:12]
    works('inspect ID', ['inspect', i])
    refused('env stop ID', ['env', 'stop', i], [C], 'is a container')
    refused('env rm ID', ['env', 'rm', '-f', i], [C], 'is a container')
    works('start ID', ['start', i])
    works('stop ID', ['stop', '-t', '1', i])


def running_programs():
    put(E, 'stopped')
    put(C, 'stopped')
    for words in (['run', E], ['run', E, 'true'], ['run', '--rm', E, 'true'], ['run', '-d', E],
                  ['run', '--name', C2, E, 'true'], ['container', 'run', E, 'true']):
        refused(' '.join(words).replace(E, 'ENV').replace(C2, 'NAME'), words, [E], 'is an environment')
    check('none of those made a container', state(C2) is None, state(C2))
    works('env run ENV PROGRAM', ['env', 'run', E, 'true'])
    works('environment run ENV PROGRAM', ['environment', 'run', E, 'true'])
    works('run IMAGE', ['run', '--rm', 'alpine:3', 'true'])
    refused('env run CONTAINER', ['env', 'run', C, 'true'], [C], 'is a container')
    refused('env run NOTHING', ['env', 'run', NONE, 'true'], [E], 'no such environment')
    refused('env run -d', ['env', 'run', '-d', E, 'true'], [E], 'not for env run')


def env_only():
    put(E, 'stopped')
    put(C, 'stopped')
    for words in (['shell', C], ['gui', C, 'true'], ['apps', C], ['copy', C, E2], ['backup', C, D + '/b'], ['ssh', C]):
        refused('env %s CONTAINER' % words[0], ['env', *words], [C], 'is a container')
    check('no copy of a container was made', state(E2) is None, state(E2))
    works('env copy', ['env', 'copy', E, E2])
    linoxs('env', 'rm', '-f', E2)
    works('copy (bare shortcut)', ['copy', E, E2])
    linoxs('env', 'rm', '-f', E2)
    works('env backup', ['env', 'backup', E, D + '/b.tar.gz'])
    refused('env restore onto a container', ['env', 'restore', D + '/b.tar.gz', C], [C], 'exists')
    works('env restore', ['env', 'restore', D + '/b.tar.gz', E2])
    linoxs('env', 'rm', '-f', E2)


def names():
    put(E, 'stopped')
    put(C, 'stopped')
    refused('env new with a container\'s name', ['env', 'new', C, 'alpine:3'], [C], 'exists')
    refused('create with an environment\'s name', ['create', '--name', E, 'alpine:3'], [E], '')
    refused('run -d with an environment\'s name', ['run', '-d', '--name', E, 'alpine:3'], [E], '')
    refused('create --image', ['create', E2, '--image', 'alpine:3'], [E], 'environment new')
    for verb in ('ps', 'images', 'rmi', 'pull', 'logs', 'kill', 'create', 'build', 'prune', 'volume', 'compose', 'system'):
        refused('env %s' % verb, ['env', verb], [E, C], 'not one of its commands')


def listing():
    put(E, 'running')
    put(C, 'running')
    ls = [l.split()[0] for l in linoxs('env', 'ls').stdout.splitlines()[1:]]
    check('env ls: the environment, not the container', E in ls and C not in ls, ls)
    for words in (['ls'], ['env', 'ls'], ['ls', '--format', 'json'], ['env', 'ls', '--format', 'json']):
        out = linoxs(*words).stdout
        got = [e['Name'] for e in json.loads(out)] if 'json' in words else out.split()
        check('%s: no container' % ' '.join(words), E in got and C not in got, got)
    ps = linoxs('ps', '-a', '--format', '{{.Names}}').stdout.split()
    check('ps -a: the container, not the environment', C in ps and E not in ps, ps)
    for pre, mine, other in (([], C, E), (['env'], E, C)):
        out = linoxs(*pre, 'stats', '--no-stream', '--format', '{{.Name}}').stdout.split()
        check('%sstats with no name: its own kind' % ('env ' if pre else ''), mine in out and other not in out, out)
    works('ps --in ENV', ['ps', '--in', E])
    works('ps --in CONTAINER', ['ps', '--in', C])
    linoxs('rm', '-f', C)
    r = linoxs('container', 'prune', '-f')
    check('container prune leaves environments', state(E) is not None, r.stdout)


def compose():
    with open(D + '/compose.yaml', 'w') as f:
        f.write('services:\n  a:\n    image: alpine:3.21\n    command: sleep 1000\n')
    m = 'compose-' + P
    works('compose up', ['compose', '-p', P, 'up', '-d'])
    check('compose ls lists the project', P in linoxs('compose', 'ls').stdout.split(), linoxs('compose', 'ls').stdout)
    check('env ls does not list its machine', m not in linoxs('env', 'ls').stdout.split(), '')
    check('ls --format json does', m in [e['Name'] for e in json.loads(linoxs('ls', '--format', 'json').stdout)], '')
    check('ps does not list it', m not in linoxs('ps', '-a', '--format', '{{.Names}}').stdout.split(), '')
    for verb in ('stop', 'rm'):
        r = linoxs(verb, m)
        check('%s of its machine: refused' % verb, r.returncode != 0 and 'is an environment' in r.stderr, r.stderr)
    r = linoxs('compose', '-p', P, 'ps')
    check('compose ps: it runs still', 'running' in r.stdout, r.stdout)
    works('compose down', ['compose', '-p', P, 'down'])


with open(D + '/file', 'w') as f:
    f.write('x\n')
os.mkdir(D + '/dir')
try:
    for part in (matrix, lists, ids, running_programs, env_only, names, listing, compose):
        print('== ' + part.__name__, flush=True)
        part()
finally:
    for n in (C, C2, C + '-r'):
        linoxs('rm', '-f', n)
    for n in (E, E2, E + '-r', 'compose-' + P):
        linoxs('env', 'rm', '-f', n)
    subprocess.run(['rm', '-rf', D])
print('%d passed, %d failed' % (passed, failed))
sys.exit(failed != 0)

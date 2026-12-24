#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Linoxs.app's controls, pressed, and what they make it run.

The app runs a recording command in place of linoxs, which passes each call on
to linoxs and keeps its words and exit status. Each case presses controls
(app/UITest.swift) and compares the calls that change something; then the
environment itself is asked what became of it.

  LINOXS_HOME=STORE tools/app/ui-test.py [-v]

Needs the display awake. Environments ui-PID-* are made and removed.
"""
import json, os, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
APP = ROOT + '/build/host/Linoxs.app/Contents/MacOS/Linoxs'
D = os.path.realpath(tempfile.mkdtemp(prefix='linoxs-ui-'))
N, N2, DESK, CON = ('ui-%d-%s' % (os.getpid(), k) for k in ('a', 'b', 'd', 'c'))
failed = 0

# What only reads: not what a button is for
def reads(w):
    return w[:1] in (['ls'], ['ps']) or (w[:1] == ['apps'] and '--format' in w)


# Opens a window, a Terminal or takes minutes: recorded, not run
RECORD = '''#!/usr/bin/env python3
import json, os, subprocess, sys
a = sys.argv[1:]
if a[:1] == ['ui-terminal']:
    a = ['ui-terminal', open(a[1]).read().rstrip().split('\\n')[-1]]
    status = 0
elif a[:1] == ['desktop']:
    status = 0
else:
    status = subprocess.run([%r] + a).returncode
with open(%r, 'a') as f:
    f.write(json.dumps([a, status]) + '\\n')
sys.exit(status)
''' % (LINOXS, D + '/calls')


def linoxs(*a):
    return subprocess.run([LINOXS, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=600)


def env(name):
    return next((e for e in json.loads(linoxs('ls', '--format', 'json').stdout) if e['Name'] == name), None)


def ui(view, *steps, pick=None):
    """The calls that change something, as (words, status); and what it said"""
    open(D + '/calls', 'w').close()
    e = dict(os.environ, LINOXS_UI_CLI=D + '/linoxs')
    if pick:
        e['LINOXS_UI_PICK'] = pick
    try:
        r = subprocess.run([APP, '--ui', view, *steps], stdin=subprocess.DEVNULL, capture_output=True,
                           text=True, env=e, timeout=150)
        said = r.stdout + r.stderr
        status = r.returncode
    except subprocess.TimeoutExpired as x:
        said, status = 'timed out: %s' % x.stdout, -1
    calls = [json.loads(l) for l in open(D + '/calls')]
    return [(w, s) for w, s in calls if not reads(w)], status, said


def case(what, view, steps, want, after=None, pick=None):
    global failed
    calls, status, said = ui(view, *steps, pick=pick)
    want = [(w, 0) for w in want]
    ok = status == 0 and calls == want and 'problem:' not in said
    state = after() if ok and after else True
    if ok and state is True:
        print('PASS  ' + what)
    else:
        failed += 1
        print('FAIL  %s: app status %d\n  ran:  %s\n  want: %s\n  state: %s\n%s'
              % (what, status, calls, want, state, said if '-v' in sys.argv else said[-1500:]))


def has(name, **want):
    def check():
        e = env(name)
        got = None if e is None else {k: e[k] for k in want}
        return got == want or got
    return check


def main():
    global failed
    with open(D + '/linoxs', 'w') as f:
        f.write(RECORD)
    os.chmod(D + '/linoxs', 0o755)
    os.mkdir(D + '/shared')
    page = 'main:' + N
    up = ['environment', 'start', N]

    case('New Environment: Create', 'new:env', ['type:0:' + N, 'type:1:alpine:3', 'press:Create'],
         [['environment', 'new', N, 'alpine:3']], has(N, Image='alpine:3', State='stopped', Systemd=False))
    case('New Environment with systemd and Mac files', 'new:env',
         ['type:0:' + N2, 'type:1:alpine:3', 'toggle:Run systemd', 'toggle:Your home folder and drives', 'press:Create'],
         [['environment', 'new', N2, 'alpine:3', '--init', 'systemd', '--mac-files']],
         has(N2, Systemd=True, MacFiles=True))
    case('New Desktop: Create (recorded only)', 'new:desktop', ['type:0:' + DESK, 'press:Create'],
         [['desktop', 'new', DESK, 'xfce']])
    case('New Desktop: Plasma, without the Mac files', 'new:desktop',
         ['type:0:' + DESK, 'menu:KDE Plasma', 'toggle:Your home folder and drives', 'press:Create'],
         [['desktop', 'new', DESK, 'plasma', '--no-mac-files']])

    case('Start', page, ['press:Start', 'shows:Shut Down'], [up], has(N, State='running'))
    case('Shut Down', page, ['press:Shut Down', 'shows:Start'], [['environment', 'stop', N]],
         has(N, State='stopped'))
    case('Open Shell', page, ['press:Open Shell'], [['ui-terminal', "exec '%s' shell '%s'" % (D + '/linoxs', N)]])
    case('menu: Memory', page, ['menu:Memory/3 GB'], [['environment', 'update', '-m', '3072M', N]],
         has(N, MemorySize=3 << 30))
    case('menu: CPUs', page, ['menu:CPUs/2'], [['environment', 'update', '--cpus', '2', N]], has(N, Cpus=2))
    case('menu: Mac home and drives, on', page, ['menu:Your Mac Home & Drives'],
         [['environment', 'update', '--mac-files', N]], has(N, MacFiles=True))
    case('menu: Mac home and drives, off', page, ['menu:Your Mac Home & Drives'],
         [['environment', 'update', '--no-mac-files', N]], has(N, MacFiles=False))
    case('menu: Share a Folder or File', page, ['menu:Share a Folder or File…'],
         [['environment', 'update', '-v', D + '/shared:/mnt/shared', N]], pick=D + '/shared')
    case('menu: Share a Folder Now, while it runs', page,
         ['press:Start', 'shows:Shut Down', 'menu:Share a Folder Now…'],
         [up, ['environment', 'share', N, D + '/shared']], pick=D + '/shared')
    case('Build List', page, ['press:Build List'], [['apps', N]])
    case('menu: Refresh App List', page, ['menu:Refresh App List'], [['apps', N]])
    linoxs('env', 'stop', N)
    case('Resize Disk: the sheet and its button', page, ['menu:Resize Disk…', 'press:Resize'],
         [['environment', 'update', '--size', '32G', N]], has(N, DiskSize=32 << 30))

    # N2 as a desktop: what the app goes by is this file (desktop itself is only recorded)
    with open(os.path.join(os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs')), 'envs', N2, 'desktop'), 'w') as f:
        f.write('xfce\n')
    case('Open Desktop', 'main:' + N2, ['press:Open Desktop'], [['desktop', N2, '1440x900']])
    case('menu: Desktop Size, then Open Desktop', 'main:' + N2,
         ['menu:Desktop Size/1920x1200', 'press:Open Desktop'], [['desktop', N2, '1920x1200']])
    case('menu bar: Xfce Desktop', 'menubar', ['menu:%s/Xfce Desktop' % N2], [['desktop', N2]])

    # A container is not the app's: its buttons are for environments
    linoxs('run', '-d', '--name', CON, 'alpine:3', 'sleep', '1000')
    r = subprocess.run([APP, '--menu'], capture_output=True, text=True, timeout=60)
    ok = N in r.stdout and CON not in r.stdout
    failed += not ok
    print(('PASS  ' if ok else 'FAIL  ') + 'the app lists no container' + ('' if ok else ': ' + r.stdout))

    linoxs('env', 'start', N)
    case('menu bar: Stop', 'menubar', ['menu:%s/Stop' % N], [['environment', 'stop', N]], has(N, State='stopped'))
    case('menu bar: Start', 'menubar', ['menu:%s/Start' % N], [up], has(N, State='running'))
    case('menu bar: Terminal', 'menubar', ['menu:%s/Terminal' % N],
         [['ui-terminal', "exec '%s' shell '%s'" % (D + '/linoxs', N)]])
    linoxs('env', 'start', N2)
    # Stop All stops every environment that runs: only when they are all ours
    others = [e['Name'] for e in json.loads(linoxs('ls', '--format', 'json').stdout)
              if e['State'] == 'running' and e['Name'] not in (N, N2)]
    if others:
        print('SKIP  menu bar: Stop All (others run: %s)' % ' '.join(others))
    else:
        order = [e['Name'] for e in json.loads(linoxs('ls', '--format', 'json').stdout) if e['State'] == 'running']
        case('menu bar: Stop All', 'menubar', ['press:Stop All'], [['environment', 'stop', *order]],
             has(N, State='stopped'))
    linoxs('env', 'stop', N, N2)

    case('Delete: asked first, then removed', page, ['menu:Delete…', 'press:Delete'],
         [['environment', 'rm', '-f', N]], lambda: env(N) is None or 'still there')


try:
    main()
finally:
    linoxs('rm', '-f', CON)
    for n in (N, N2, DESK):
        linoxs('env', 'rm', '-f', n)
    subprocess.run(['rm', '-rf', D])
print('%d failed' % failed)
sys.exit(failed != 0)

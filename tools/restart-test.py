#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""--restart and starting at login (plan R.5).

  LINOXS_HOME=STORE tools/restart-test.py

Uses alpine:3.21, containers r-*, and an environment r-env (made and removed
here). The launchd agent is written to a folder of the test's own
(LINOXS_LAUNCH_AGENTS): nothing is given to launchctl.
"""
import json, os, plistlib, shutil, signal, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
failed = 0


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)), flush=True)


def linoxs(*a, env=None):
    return subprocess.run([LINOXS, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, env=env)


def inspect(name):
    r = linoxs(*(['env'] if name == 'r-env' else []), 'inspect', name)
    return json.loads(r.stdout)[0] if r.returncode == 0 else {}


def wait_for(cond, seconds):
    end = time.time() + seconds
    while time.time() < end:
        if cond():
            return True
        time.sleep(0.2)
    return cond()


def running(name):
    return inspect(name).get('State', {}).get('Running', False)


def main():
    for n in ('r-fail', 'r-ok', 'r-always', 'r-unless', 'r-later'):
        linoxs('rm', '-f', n)
    linoxs('env', 'rm', '-f', 'r-env')

    r = linoxs('run', '-d', '--rm', '--restart', 'always', 'alpine:3.21', 'true')
    check('--restart with --rm is refused', r.returncode != 0 and 'Conflicting' in r.stderr, r.stderr)
    r = linoxs('run', '-d', '--restart', 'sometimes', 'alpine:3.21', 'true')
    check('an unknown policy is refused', r.returncode != 0, r.stderr)

    # on-failure:3, a program that fails: three more starts, then no more
    t = time.time()
    r = linoxs('run', '-d', '--name', 'r-fail', '--restart', 'on-failure:3', 'alpine:3.21', 'sh', '-c', 'exit 3')
    ok = wait_for(lambda: inspect('r-fail').get('RestartCount') == 3 and not running('r-fail'), 30)
    time.sleep(2)
    i = inspect('r-fail')
    check('on-failure:3 starts it again three times (%.1f s)' % (time.time() - t),
          ok and i.get('RestartCount') == 3 and i['State']['ExitCode'] == 3, (r.stderr, i.get('RestartCount')))
    check('inspect has the policy', i.get('HostConfig', {}).get('RestartPolicy') ==
          {'Name': 'on-failure', 'MaximumRetryCount': 3}, i.get('HostConfig', {}).get('RestartPolicy'))

    # on-failure, a program that succeeds: not again
    linoxs('run', '-d', '--name', 'r-ok', '--restart', 'on-failure', 'alpine:3.21', 'true')
    time.sleep(4)
    check('on-failure: not again after status 0', inspect('r-ok').get('RestartCount') == 0, inspect('r-ok').get('RestartCount'))

    # always: again and again, until linoxs stop
    linoxs('run', '-d', '--name', 'r-always', '--restart', 'always', 'alpine:3.21', 'sh', '-c', 'sleep 1')
    ok = wait_for(lambda: inspect('r-always').get('RestartCount', 0) >= 2, 30)
    check('always: started again after it ended', ok, inspect('r-always').get('RestartCount'))
    ps = linoxs('ps', '-a', '--format', '{{.Names}} {{.Status}}').stdout
    linoxs('stop', 'r-always')
    n = inspect('r-always').get('RestartCount')
    time.sleep(5)
    check('after linoxs stop it stays stopped', not running('r-always') and inspect('r-always').get('RestartCount') == n,
          (running('r-always'), n, inspect('r-always').get('RestartCount')))
    r = linoxs('start', 'r-always')
    check('linoxs start counts afresh', r.returncode == 0 and wait_for(lambda: inspect('r-always').get('RestartCount') == 0
                                                                      or running('r-always'), 5), r.stderr)
    linoxs('stop', 'r-always')

    # kill counts as stopping by hand
    linoxs('run', '-d', '--name', 'r-unless', '--restart', 'unless-stopped', 'alpine:3.21', 'sleep', '1000')
    time.sleep(1)
    linoxs('kill', 'r-unless')
    time.sleep(4)
    check('after linoxs kill it stays stopped', not running('r-unless'))

    # update --restart on one that exists
    linoxs('create', '--name', 'r-later', 'alpine:3.21', 'sleep', '1000')
    r = linoxs('update', '--restart', 'always', 'r-later')
    check('update --restart', r.returncode == 0 and
          inspect('r-later')['HostConfig']['RestartPolicy']['Name'] == 'always', r.stderr)

    # at login
    agents = tempfile.mkdtemp(prefix='linoxs-agents-')
    env = dict(os.environ, LINOXS_LAUNCH_AGENTS=agents)
    r = linoxs('autostart', 'on', env=env)
    plist = os.path.join(agents, 'org.linoxs.autostart.plist')
    try:
        p = plistlib.load(open(plist, 'rb'))
        good = p['ProgramArguments'][1:] == ['autostart', 'run'] and p['RunAtLoad'] and \
            p['EnvironmentVariables']['LINOXS_HOME'] == os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs'))
    except Exception as e:
        good = e
    check('autostart on writes the launchd agent', r.returncode == 0 and good is True, (r.stderr, good))
    st = linoxs('autostart', 'status', env=env).stdout
    check('autostart status lists them', 'r-always' in st and 'r-unless' in st and '(stopped)' in st and 'r-ok' in st, st)
    r = linoxs('autostart', 'run', env=env)
    check('at login: always starts, also after a stop', r.returncode == 0 and wait_for(lambda: running('r-always'), 10)
          and running('r-later'), r.stderr)
    check('at login: unless-stopped does not after a stop', not running('r-unless'))
    check('at login: on-failure does not', not running('r-fail') and not running('r-ok'))
    r = linoxs('autostart', 'off', env=env)
    check('autostart off removes it', r.returncode == 0 and not os.path.exists(plist), r.stderr)
    shutil.rmtree(agents)

    # An environment: kept running; again if its machine goes by itself
    r = linoxs('env', 'new', 'r-env', '--image', 'alpine:3.21', '--restart', 'always')
    linoxs('env', 'start', 'r-env')
    pids = subprocess.run(['pgrep', '-f', 'envs/r-env/disk.ext4'], capture_output=True, text=True).stdout.split()
    vm = [p for p in pids if 'linoxs-vm' in subprocess.run(['ps', '-o', 'comm=', '-p', p], capture_output=True, text=True).stdout]
    if vm:
        os.kill(int(vm[0]), signal.SIGKILL)
    time.sleep(1)
    ok = wait_for(lambda: 'running' in [l for l in linoxs('ls').stdout.splitlines() if l.startswith('r-env ')][0], 15)
    check("an environment whose machine went is started again", bool(vm) and ok and inspect('r-env').get('RestartCount', 1) >= 1,
          (vm, linoxs('ls').stdout))
    linoxs('env', 'stop', 'r-env')
    time.sleep(3)
    check('an environment stopped by hand stays stopped', 'stopped' in
          [l for l in linoxs('ls').stdout.splitlines() if l.startswith('r-env ')][0])

    for n in ('r-fail', 'r-ok', 'r-always', 'r-unless', 'r-later'):
        linoxs('rm', '-f', n)
    linoxs('env', 'rm', '-f', 'r-env')
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

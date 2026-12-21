#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""linoxs compose: a project's services in one machine (plan R.8, decision 0021).

  LINOXS_HOME=STORE tools/compose/compose-test.py

Uses nginx:alpine, redis:8-alpine and alpine:3.21 (docker.io), the machine
compose-lxtest, and port 18181. Everything is removed at the end.
"""
import os, shutil, subprocess, sys, tempfile, time, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
HOME = os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs'))
failed = 0
D = tempfile.mkdtemp(prefix='lxtest-')
PORT = 18181


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)[-600:]), flush=True)


def compose(*a, input=None, timeout=600):
    return subprocess.run([LINOXS, 'compose', '-p', 'lxtest', *a], cwd=D, input=input, capture_output=True,
                          text=True, timeout=timeout, stdin=None if input else subprocess.DEVNULL)


def get(seconds=20):
    end = time.time() + seconds
    while True:
        try:
            return urllib.request.urlopen('http://127.0.0.1:%d/' % PORT, timeout=3).read().decode()
        except Exception as e:
            if time.time() > end:
                return 'error: %s' % e
            time.sleep(0.3)


def machines():
    return [l.split()[0] for l in subprocess.run([LINOXS, 'ls'], capture_output=True, text=True).stdout.splitlines()[1:]]


FILE = '''
name: ignored-by-p
services:
  web:
    image: nginx:alpine
    ports: ["${PORT}:80"]
    volumes: ["./site:/usr/share/nginx/html:ro"]
    depends_on:
      cache: {condition: service_started}
  cache:
    image: redis:8-alpine
    volumes: ["data:/data"]
    networks:
      default: {aliases: [store]}
  worker:
    image: alpine:3.21
    environment:
      GREETING: ${GREETING:-hello}
      FROM_FILE:
    env_file: [worker.env]
    working_dir: /tmp
    user: nobody
    command: ["sh", "-c", "echo worker $$GREETING $$FROM_ENV_FILE in $$(pwd) as $$(id -un); exec sleep 3600"]
  flaky:
    image: alpine:3.21
    restart: on-failure:2
    command: sh -c 'echo try; exit 3'
volumes:
  data:
'''


def main():
    os.makedirs(D + '/site')
    open(D + '/site/index.html', 'w').write('<p>from the Mac</p>\n')
    open(D + '/compose.yaml', 'w').write(FILE)
    open(D + '/.env', 'w').write('PORT=%d\n' % PORT)
    open(D + '/worker.env', 'w').write('FROM_ENV_FILE=from-env-file\n')
    os.environ['FROM_FILE'] = 'x'

    compose('down', '-v')		# what an earlier run left
    r = compose('config')
    check('config reads the file, with .env', r.returncode == 0 and '%d:80' % PORT in r.stdout and 'GREETING=hello' in r.stdout,
          r.stdout + r.stderr)

    t = time.time()
    r = compose('up', '-d')
    check('up -d (%.0f s)' % (time.time() - t), r.returncode == 0, r.stdout + r.stderr)
    check('one machine for the project', machines().count('compose-lxtest') == 1 and
          not any(m.startswith('lxtest') for m in machines()), machines())
    check('a published port, and a folder of the Mac', get().strip() == '<p>from the Mac</p>', get())

    r = compose('exec', '-T', 'web', 'sh', '-c', 'wget -qO- http://web/ >/dev/null && printf "PING\\r\\n" | nc -w 2 cache 6379; '
                'printf "PING\\r\\n" | nc -w 2 store 6379')
    check('services reach each other by name and alias', r.stdout.split() == ['+PONG', '+PONG'], r.stdout + r.stderr)

    time.sleep(2)
    r = compose('logs', 'worker')
    check('environment, env_file, working_dir and user', 'worker | worker hello from-env-file in /tmp as nobody' in r.stdout,
          r.stdout + r.stderr)
    r = compose('exec', '-T', 'worker', 'sh', '-c', 'hostname; cat /proc/1/cmdline | tr "\\0" " "; echo; ls /proc | grep -c "^[0-9]"')
    words = r.stdout.split('\n')
    check('each service has its own host name and processes', words[0] == 'worker' and words[1].startswith('sleep 3600')
          and int(words[2]) <= 5, r.stdout)

    ok = False
    for _ in range(60):
        ps = compose('ps').stdout
        if 'exited (3)' in ps:
            ok = True
            break
        time.sleep(0.5)
    tries = compose('logs', 'flaky').stdout.count('flaky | try')
    check('restart: on-failure:2 (three tries, then exited)', ok and tries == 3, (ps, tries))

    compose('exec', '-T', 'cache', 'redis-cli', 'set', 'k', 'kept')
    compose('exec', '-T', 'cache', 'redis-cli', 'save')
    r = compose('stop')
    check('stop', r.returncode == 0 and 'stopped' in compose('ps').stdout and get(2).startswith('error'), r.stderr)
    r = compose('up', '-d')
    v = compose('exec', '-T', 'cache', 'redis-cli', 'get', 'k').stdout.strip()
    check('up again: the named volume kept its data', r.returncode == 0 and v == 'kept', r.stderr + v)
    check('and the page is there again', get().strip() == '<p>from the Mac</p>')

    # a change in the file: up again changes it
    open(D + '/compose.yaml', 'w').write(FILE.replace('${PORT}:80', '${PORT}:80", "%d:80' % (PORT + 1)))
    r = compose('up', '-d')
    try:
        two = urllib.request.urlopen('http://127.0.0.1:%d/' % (PORT + 1), timeout=5).read().decode().strip()
    except Exception as e:
        two = str(e)
    check('a changed file: up brings it about', r.returncode == 0 and two == '<p>from the Mac</p>', r.stderr + two)

    r = compose('down', '-v')
    vols = subprocess.run([LINOXS, 'volume', 'ls'], capture_output=True, text=True).stdout
    check('down -v removes the machine, the roots and the volumes', r.returncode == 0 and 'compose-lxtest' not in machines()
          and 'lxtest_' not in vols, (r.stderr, vols))

    open(D + '/compose.yaml', 'w').write('services:\n  a: {image: alpine:3.21, build: .}\n')
    r = compose('up', '-d')
    check('build: is refused with a reason', r.returncode != 0 and 'does not build' in r.stderr, r.stderr)
    shutil.rmtree(D)
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

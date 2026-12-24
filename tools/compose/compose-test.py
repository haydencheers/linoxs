#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""linoxs compose: a project's services in one machine (plan R.8, decision 0021).

  LINOXS_HOME=STORE tools/compose/compose-test.py

Uses nginx:alpine, redis:8-alpine, alpine:3.21 and moby/buildkit (docker.io),
the machine compose-lxtest, and port 18181. Everything is removed at the end.
"""
import json
import os, re, shutil, subprocess, sys, tempfile, time, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
HOME = os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs'))
failed = 0
D = tempfile.mkdtemp(prefix='lxtest-')
PORT = 18181
BEGAN = time.time()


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
    # the JSON: plain ls leaves Compose's machines out (decision 0028)
    out = subprocess.run([LINOXS, 'ls', '--format', 'json'], capture_output=True, text=True).stdout
    return [e['Name'] for e in json.loads(out)]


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


HEALTH = '''
services:
  migrate:
    image: alpine:3.21
    command: sh -c 'sleep 1; echo migrated > /shared/m'
    volumes: ["shared:/shared"]
  db:
    image: alpine:3.21
    command: sh -c 'sleep 2; touch /tmp/ready; exec sleep 3600'
    healthcheck:
      test: test -f /tmp/ready
      interval: 1s
      timeout: 2s
      retries: 2
  app:
    image: alpine:3.21
    command: sh -c 'cat /shared/m; exec sleep 3600'
    volumes: ["shared:/shared"]
    depends_on:
      migrate: {condition: service_completed_successfully}
      db: {condition: service_healthy}
volumes:
  shared:
'''


STOP = '''
services:
  slow:
    image: alpine:3.21
    stop_grace_period: 20s
    command: ["sh", "-c", "trap 'echo got TERM; sleep 11; echo bye; exit 0' TERM; while :; do sleep 0.2; done"]
  deaf:
    image: alpine:3.21
    stop_grace_period: 2s
    command: sleep 3600
  inited:
    image: alpine:3.21
    init: true
    stop_grace_period: 30s
    command: sleep 3600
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
    for _ in range(30):	# up -d returns once started, not once ready (as compose)
        v = compose('exec', '-T', 'cache', 'redis-cli', 'get', 'k').stdout.strip()
        if v == 'kept':
            break
        time.sleep(0.5)
    check('up again: the named volume kept its data', r.returncode == 0 and v == 'kept', r.stderr + v)
    check('and the page is there again', get().strip() == '<p>from the Mac</p>')

    # a change in the file: up again changes it
    open(D + '/compose.yaml', 'w').write(FILE.replace('${PORT}:80', '${PORT}:80", "%d:80' % (PORT + 1)))
    r = compose('up', '-d')
    for _ in range(30):
        try:
            two = urllib.request.urlopen('http://127.0.0.1:%d/' % (PORT + 1), timeout=5).read().decode().strip()
            break
        except Exception as e:
            two = str(e)
            time.sleep(0.5)
    check('a changed file: up brings it about', r.returncode == 0 and two == '<p>from the Mac</p>', r.stderr + two)

    r = compose('down', '-v')
    vols = subprocess.run([LINOXS, 'volume', 'ls'], capture_output=True, text=True).stdout
    check('down -v removes the machine, the roots and the volumes', r.returncode == 0 and 'compose-lxtest' not in machines()
          and 'lxtest_' not in vols, (r.stderr, vols))

    # health checks and depends_on's conditions
    open(D + '/compose.yaml', 'w').write(HEALTH)
    t = time.time()
    r = compose('up', '-d')
    took = time.time() - t
    ps = compose('ps').stdout
    log = compose('logs', 'app').stdout
    check('app waits for migrate to end and db to be healthy (%.0f s)' % took,
          r.returncode == 0 and 'app | migrated' in log and 'running (healthy)' in ps and took >= 2,
          (r.stdout + r.stderr, ps, log))
    check('migrate exited 0', 'exited (0)' in ps, ps)
    compose('down', '-v')
    open(D + '/compose.yaml', 'w').write(HEALTH.replace('test -f /tmp/ready', 'false'))
    r = compose('up', '-d')
    check('an unhealthy dependency fails up', r.returncode != 0 and 'db is unhealthy' in r.stderr, r.stderr)
    compose('down', '-v')
    open(D + '/compose.yaml', 'w').write(HEALTH.replace('healthcheck:', 'labels:'))
    r = compose('up', '-d')
    check('service_healthy without a healthcheck is an error', r.returncode != 0 and 'has no healthcheck' in r.stderr,
          r.stderr)
    compose('down', '-v')

    # the image's own HEALTHCHECK (tools/m6/make-test-image.py), from a registry here
    lay = D + '/layout'
    subprocess.run(['python3', '-I', ROOT + '/tools/m6/make-test-image.py', ROOT + '/build/m4/bin/busybox', lay], check=True)
    reg = subprocess.Popen(['python3', '-I', ROOT + '/tools/m6/registry.py', lay, D + '/port'],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    for _ in range(30):
        if os.path.exists(D + '/port') and open(D + '/port').read().strip():
            break
        time.sleep(0.2)
    img = 'localhost:%s/test/app:1' % open(D + '/port').read().strip()
    open(D + '/compose.yaml', 'w').write('''
services:
  sick:
    image: %s
    entrypoint: ["busybox", "sleep", "3600"]
  after:
    image: alpine:3.21
    command: sleep 3600
    depends_on: {sick: {condition: service_healthy}}
''' % img)
    r = compose('up', '-d')
    ps = compose('ps').stdout
    check("the image's own health check", r.returncode == 0 and 'running (healthy)' in ps and
          ps.count('running') == 2, (r.stderr, ps))
    compose('down', '-v')
    reg.terminate()
    subprocess.run([LINOXS, 'rmi', img], capture_output=True)

    # stopping: each service's own grace and signal, also when the machine
    # itself is stopped; init: true for a PID 1 that has no SIGTERM handler
    open(D + '/compose.yaml', 'w').write(STOP)
    r = compose('up', '-d')
    time.sleep(2)
    t = time.time()
    st = subprocess.run([LINOXS, 'env', 'stop', 'compose-lxtest'], capture_output=True, text=True, timeout=120)
    took = time.time() - t
    log = compose('logs').stdout
    ps = compose('ps').stdout
    state = {l.split()[0]: ' '.join(l.split()[1:3]) for l in ps.splitlines()[1:] if l.split()}
    check('stopping the machine stops its services first (%.0f s)' % took,
          r.returncode == 0 and st.returncode == 0 and re.search(r'slow +\| got TERM', log), (r.stderr, st.stderr, log))
    check('stop_grace_period beyond 10 s is waited for', re.search(r'slow +\| bye', log) and state.get('slow') == 'exited (0)',
          (log, ps))
    check('a shorter stop_grace_period, then SIGKILL', state.get('deaf') == 'exited (137)' and took < 19, (ps, took))
    check('init: true passes SIGTERM to a program that has no handler', state.get('inited') == 'exited (143)', ps)
    compose('down', '-v')

    # build: with linoxs build (decision 0026): a service's own image
    os.makedirs(D + '/app')
    open(D + '/app/Dockerfile', 'w').write('FROM alpine:3.21\nARG MSG=none\nRUN echo "$MSG" >/msg\n'
                                           'CMD ["sh", "-c", "cat /msg; sleep 600"]\n')
    open(D + '/app/Other.file', 'w').write('FROM alpine:3.21\nRUN echo other >/msg\nCMD ["sleep", "600"]\n')
    open(D + '/compose.yaml', 'w').write(
        'services:\n'
        '  app:\n    build:\n      context: ./app\n      args:\n        MSG: built-by-compose\n'
        '  named:\n    image: lxtest-named:1\n    build: {context: app, dockerfile: Other.file}\n')
    r = compose('up', '-d')
    msg = compose('exec', 'app', 'cat', '/msg').stdout.strip()
    other = compose('exec', 'named', 'cat', '/msg').stdout.strip()
    check('build: builds the images, with args and dockerfile, then runs them',
          r.returncode == 0 and msg == 'built-by-compose' and other == 'other', (r.stderr[-400:], msg, other))
    imgs = subprocess.run([LINOXS, 'images'], capture_output=True, text=True).stdout
    check('named PROJECT-SERVICE, or as image: says', 'lxtest-app:latest' in imgs and 'lxtest-named:1' in imgs, imgs[-300:])
    r = compose('up', '-d')
    check('up again: not built again', r.returncode == 0 and 'Building' not in r.stderr, r.stderr[-300:])
    open(D + '/app/Dockerfile', 'w').write('FROM alpine:3.21\nRUN echo changed >/msg\nCMD ["sh", "-c", "cat /msg; sleep 600"]\n')
    r = compose('up', '-d', '--build')
    msg = compose('exec', 'app', 'cat', '/msg').stdout.strip()
    check('up --build: built again, and the service has the new image', r.returncode == 0 and 'Building' in r.stderr and
          msg == 'changed', (r.stderr[-300:], msg))
    r = compose('build')
    check('compose build builds them all', r.returncode == 0 and r.stderr.count('Built') == 2, r.stderr[-300:])
    compose('down', '-v')
    subprocess.run([LINOXS, 'rmi', 'lxtest-app', 'lxtest-named:1'], capture_output=True)
    open(D + '/compose.yaml', 'w').write('services:\n  a: {build: ./missing}\n')
    r = compose('up', '-d')
    check('a build that fails stops up, with the reason', r.returncode != 0 and 'did not build' in r.stderr, r.stderr[-300:])
    left = [x for x in os.listdir(HOME + '/volumes') if x.startswith('.old-') and
            os.stat(HOME + '/volumes/' + x).st_ctime > BEGAN and os.path.exists(HOME + '/volumes/' + x + '/image')]
    check('down leaves nothing of the services\' volumes', not left, left)
    shutil.rmtree(D)
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

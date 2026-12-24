#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""linux/amd64 images under QEMU's user mode (plan R.9, decision 0022).

  LINOXS_HOME=STORE tools/amd64/amd64-test.py [--measure]

For compatibility only: amd64 programs are translated, several times slower.
Pulls amd64 (and arm64) images from Docker Hub; uses ports 49100-49102, the
environments t-amd64-env and t-amd64-sd, and the Compose project lxamd64.
Everything it makes is removed at the end. --measure also times start-up and
a shell loop against arm64.
"""
import os, re, shutil, subprocess, sys, tempfile, time, urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
B = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
AMD = ['--platform', 'linux/amd64']
failed = 0


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)[-700:]), flush=True)


def lx(*a, timeout=900, cwd=None):
    r = subprocess.run([B, *a], capture_output=True, text=True, timeout=timeout, cwd=cwd, stdin=subprocess.DEVNULL)
    r.out = r.stdout.strip()
    return r


def get(port, seconds=120):
    end = time.time() + seconds
    while True:
        try:
            return urllib.request.urlopen('http://127.0.0.1:%d/' % port, timeout=5).read().decode()
        except Exception as e:
            if time.time() > end:
                return 'error: %s' % e
            time.sleep(0.5)


def quiet(*a):
    subprocess.run([B, *a], capture_output=True, stdin=subprocess.DEVNULL)


def main():
    measure = '--measure' in sys.argv
    D = tempfile.mkdtemp(prefix='lxamd64-')
    for e in ('t-amd64-env', 't-amd64-sd'):
        quiet('env', 'rm', '-f', e)
    for c in ('t-amd64-web', 't-amd64-db'):
        quiet('rm', '-f', c)
    quiet('compose', '-p', 'lxamd64', 'down', '-v')
    quiet('env', 'rm', '-f', 'compose-lxamd64')
    quiet('volume', 'rm', 't-amd64-data')

    # images: both platforms under one name; plain run stays arm64
    r = lx('pull', *AMD, 'alpine:3.21')
    check('pull --platform linux/amd64', r.returncode == 0, r.stderr)
    r = lx('run', '--rm', *AMD, 'alpine:3.21', 'uname', '-m')
    check('run: uname -m says x86_64', r.out == 'x86_64', r.stdout + r.stderr)
    r = lx('run', '--rm', 'alpine:3.21', 'uname', '-m')
    check('the same name without --platform stays arm64', r.out == 'aarch64', r.stdout + r.stderr)
    imgs = lx('images').out
    check('images says which is amd64', re.search(r'alpine:3\.21 .*linux/amd64', imgs) is not None, imgs)
    r = lx('run', '--rm', *AMD, 'alpine:3.21', 'sh', '-c', 'exit 7')
    check('exit status', r.returncode == 7, r.returncode)
    r = lx('run', '--rm', *AMD, 'alpine:3.21', 'sh', '-c', 'cat /proc/sys/fs/binfmt_misc/qemu-x86_64 | head -1')
    check('QEMU registered with binfmt_misc', r.out == 'enabled', r.stdout + r.stderr)
    r = lx('run', '--rm', 'amd64/alpine:3.21', 'true')
    check('an image with only amd64 is refused without --platform, saying how',
          r.returncode != 0 and '--platform linux/amd64' in r.stderr, r.stderr)

    # a glibc distribution and its package manager
    r = lx('run', '--rm', *AMD, 'debian:13', 'sh', '-c',
           'apt-get update -qq && apt-get install -y -qq hello >/dev/null && hello && dpkg --print-architecture',
           timeout=1800)
    check('debian:13: apt-get install, then the program runs', r.out.split('\n')[-2:] == ['Hello, world!', 'amd64'],
          r.stdout + r.stderr)

    # interpreters and JITs, the likely trouble on 16 KiB pages
    r = lx('run', '--rm', *AMD, 'python:3.14-slim', 'python3', '-c',
           'import platform, ssl, sqlite3, hashlib; print(platform.machine(), sum(range(10**6)))')
    check('python', r.out == 'x86_64 499999500000', r.stdout + r.stderr)
    js = ('require("http").createServer((q,r)=>r.end("hi")).listen(0,function(){'
          'require("http").get("http://127.0.0.1:"+this.address().port,res=>res.on("data",d=>{'
          'console.log(process.arch,String(d));this.close()}))})')
    for v in ('20', '22', '24'):
        r = lx('run', '--rm', *AMD, 'node:%s-alpine' % v, 'node', '-e', js)
        check('node %s: HTTP there and back, and a clean exit' % v, r.returncode == 0 and r.out == 'x64 hi',
              (r.returncode, r.stdout + r.stderr))
    r = lx('run', '--rm', *AMD, 'eclipse-temurin:21-jdk-alpine', 'sh', '-c',
           'cd /tmp && echo \'class H{public static void main(String[] a){System.out.println(System.getProperty("os.arch"));}}\''
           ' > H.java && javac H.java && java H', timeout=1800)
    check('java: javac and the JIT', r.out == 'amd64', r.stdout + r.stderr)
    r = lx('run', '--rm', *AMD, 'golang:1.25-alpine', 'sh', '-c',
           'cd /tmp && printf \'package main\\nimport ("fmt";"runtime")\\nfunc main(){fmt.Println(runtime.GOARCH)}\\n\''
           ' > m.go && go run m.go', timeout=1800)
    check('go: build and run', r.out == 'amd64', r.stdout + r.stderr)

    # services
    r = lx('run', '-d', '--name', 't-amd64-web', *AMD, '-p', '49100:80', 'nginx:alpine')
    page = get(49100)
    check('nginx amd64, published, from the Mac', r.returncode == 0 and 'Welcome to nginx' in page, (r.stderr, page[:200]))
    quiet('rm', '-f', 't-amd64-web')
    r = lx('run', '-d', '--name', 't-amd64-db', *AMD, '-e', 'POSTGRES_PASSWORD=pw', '-v', 't-amd64-data:/var/lib/postgresql/data',
           'postgres:17-alpine')
    sql = ['exec', 't-amd64-db', 'psql', '-h', '127.0.0.1', '-U', 'postgres', '-tAc']  # TCP: not the entrypoint's first server
    ok = False
    for _ in range(240):
        if lx(*sql, 'select 1').out == '1':
            ok = True
            break
        time.sleep(0.5)
    lx(*sql, 'create table t (v text); insert into t values (\'kept\')')
    lx('stop', 't-amd64-db', timeout=120)
    lx('start', 't-amd64-db')
    v = ''
    for _ in range(240):
        v = lx(*sql, 'select v from t').out
        if v == 'kept':
            break
        time.sleep(0.5)
    check('postgres amd64: a named volume, stopped and started', ok and v == 'kept', (r.stderr, v))
    quiet('rm', '-f', 't-amd64-db')
    quiet('volume', 'rm', 't-amd64-data')

    # environments
    r = lx('env', 'new', 't-amd64-env', *AMD, '--image', 'debian:13')
    lx('env', 'start', 't-amd64-env')
    a = lx('env', 'exec', 't-amd64-env', 'uname', '-m').out
    lx('env', 'restart', 't-amd64-env')
    b = lx('env', 'exec', 't-amd64-env', 'uname', '-m').out
    check('an environment from an amd64 image, also after a restart', r.returncode == 0 and a == b == 'x86_64',
          (r.stderr, a, b))
    quiet('env', 'rm', '-f', 't-amd64-env')
    r = lx('env', 'new', 't-amd64-sd', *AMD, '--image', 'jrei/systemd-debian:12', '--init', 'systemd', timeout=1800)
    lx('env', 'start', 't-amd64-sd', timeout=600)
    st = ''
    for _ in range(120):
        st = lx('env', 'exec', 't-amd64-sd', 'systemctl', 'is-system-running').out
        if st in ('running', 'degraded'):
            break
        time.sleep(1)
    arch = lx('env', 'exec', 't-amd64-sd', 'uname', '-m').out
    check('--init systemd in an amd64 environment: running, nothing failed', st == 'running' and arch == 'x86_64',
          (r.stderr, st, arch, lx('env', 'exec', 't-amd64-sd', 'systemctl', '--failed', '--no-legend').out))
    r = lx('env', 'exec', 't-amd64-sd', 'sh', '-c', 'for p in PrivateTmp=yes PrivateNetwork=yes ProtectSystem=strict; do '
           'systemd-run --wait -q -p $p true || echo "$p failed"; done; unshare -p -f --mount-proc sh -c "echo \\$\\$"')
    check('systemd sandboxes (new namespaces through a fork) and a PID namespace', r.out == '1', r.stdout + r.stderr)
    quiet('env', 'rm', '-f', 't-amd64-sd')

    # Compose: an amd64 service beside an arm64 one, by name
    open(D + '/compose.yaml', 'w').write('''
services:
  web:
    image: nginx:alpine
    platform: linux/amd64
  probe:
    image: alpine:3.21
    command: sh -c 'until wget -qO- http://web/ >/dev/null 2>&1; do sleep 0.5; done; uname -m; sleep 3600'
''')
    r = lx('compose', '-p', 'lxamd64', 'up', '-d', cwd=D)
    arch_web = lx('compose', '-p', 'lxamd64', 'exec', '-T', 'web', 'uname', '-m', cwd=D).out
    log = ''
    for _ in range(240):
        log = lx('compose', '-p', 'lxamd64', 'logs', 'probe', cwd=D).out
        if 'aarch64' in log:
            break
        time.sleep(0.5)
    check('compose: platform: linux/amd64 beside an arm64 service, by name',
          r.returncode == 0 and arch_web == 'x86_64' and 'aarch64' in log, (r.stderr, arch_web, log))
    quiet('compose', '-p', 'lxamd64', 'down', '-v')
    quiet('env', 'rm', '-f', 'compose-lxamd64')

    if measure:
        loop = 'i=0; while [ $i -lt 300000 ]; do i=$((i+1)); done'
        for plat in ([], AMD):
            name = 'amd64' if plat else 'arm64'
            starts, loops = [], []
            for _ in range(3):
                t = time.time(); lx('run', '--rm', *plat, 'alpine:3.21', 'true'); starts.append(time.time() - t)
                t = time.time(); lx('run', '--rm', *plat, 'alpine:3.21', 'sh', '-c', loop); loops.append(time.time() - t)
            print('measure %s: start and end `true` %.2f s, shell loop of 300,000 %.2f s (medians of 3)'
                  % (name, sorted(starts)[1], sorted(loops)[1]), flush=True)

    shutil.rmtree(D)
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

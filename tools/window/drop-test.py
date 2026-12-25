#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Drags and files between Linux programs, and between them and the Mac.

Without showing anything (LINOXS_WINDOW_TEST): the window program's commands
run the same functions as the Mac's drags do, on pasteboards of their own.
The environment "drop-gui" (Debian 13 with Thunar and Mousepad, and a Mac
folder shared at /shared) is made the first time and kept in the test store.

  LINOXS_HOME=STORE tools/window/drop-test.py
"""
import os, plistlib, re, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
HOME = os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs'))
NAME = 'drop-gui'
SHARE = ROOT + '/build/m6/drop-share'
tmp = tempfile.mkdtemp(prefix='linoxs-drop-')
failed = 0


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)), flush=True)


def linoxs(*a, **k):
    return subprocess.run([LINOXS, *a], stdin=subprocess.DEVNULL, capture_output=True, text=True, **k)


def sh(script):
    r = linoxs('env', 'exec', NAME, 'sh', '-c', script)
    return (r.stdout + r.stderr).strip()


class Gui:
    n = 0

    def __init__(self, *prog):
        Gui.n += 1
        fifo = '%s/%d' % (tmp, Gui.n)
        os.mkfifo(fifo)
        self.err = open(fifo + '.err', 'w+')
        self.p = subprocess.Popen([LINOXS, 'gui', '-u', 'user', NAME, *prog], stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=self.err, text=True,
                                  env=dict(os.environ, LINOXS_WINDOW_TEST=fifo, LINOXS_WINDOW_SCALE='2'))
        self.f = open(fifo, 'w')

    def do(self, *cmds):
        a = ''
        for c in cmds:
            try:
                self.f.write(c + '\n')
                self.f.flush()
            except BrokenPipeError:
                return 'gone'
            a = self.p.stdout.readline().strip()
        return a

    def until(self, pattern, seconds=15, cmd='windows'):
        end = time.time() + seconds
        while True:
            a = self.do(cmd)
            if re.search(pattern, a) or time.time() > end or self.p.poll() is not None:
                return a
            time.sleep(0.05)

    def end(self, seconds=15):
        try:
            return self.p.wait(seconds)
        except subprocess.TimeoutExpired:
            self.p.terminate()
            return 'still running'

    def close(self):
        for _ in range(3):
            if self.p.poll() is not None:
                break
            self.do('close 0')
            time.sleep(0.5)
        self.end()

    def drop(self, board, x=300, y=250):
        """Over window 0 until the program takes it, then dropped there"""
        a = self.until(r'^[1-9]', 5, 'dragover 0 %d %d %s' % (x, y, board))
        return a, self.do('dragdrop 0 %d %d %s' % (x, y, board))


class Launched:
    """As when a file is dropped on the Dock's icon: macOS starts the app with it."""

    def __init__(self, app, *files):
        Gui.n += 1
        fifo = '%s/%d' % (tmp, Gui.n)
        os.mkfifo(fifo)
        open(fifo + '.out', 'w').close()
        self.err = fifo + '.err'
        self.p = subprocess.Popen(['open', '-n', '-g', '-W', '--env', 'LINOXS_WINDOW_TEST=' + fifo, '--env', 'LINOXS_WINDOW_SCALE=2',
                                   '--stdout', fifo + '.out', '--stderr', self.err, '-a', app, *files])
        self.out = open(fifo + '.out')
        self.f = os.fdopen(os.open(fifo, os.O_RDWR), 'w')

    def do(self, c):
        self.f.write(c + '\n')
        self.f.flush()
        a, end = '', time.time() + 15
        while not a.endswith('\n') and time.time() < end and self.p.poll() is None:
            a += self.out.readline()
            if not a:
                time.sleep(0.01)
        return a.strip()

    def until(self, pattern, seconds=30):
        end = time.time() + seconds
        while True:
            a = self.do('windows')
            if re.search(pattern, a) or time.time() > end or self.p.poll() is not None:
                return a
            time.sleep(0.1)


def setup():
    os.makedirs(SHARE, exist_ok=True)
    if NAME not in linoxs('ls').stdout.split():
        print('making the environment (once)', flush=True)
        r = linoxs('env', 'new', NAME, '--image', 'debian:13', '--size', '16G', '-v', SHARE + ':/shared')
        r = r.returncode or linoxs('env', 'run', NAME, 'sh', '-c', 'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get '
                                   'install -y -qq --no-install-recommends thunar mousepad dbus adwaita-icon-theme '
                                   'librsvg2-common shared-mime-info fonts-dejavu-core && useradd -m -s /bin/bash -u %d user' % os.getuid()).returncode
        if r:
            sys.exit('cannot make the environment')
    linoxs('env', 'start', NAME)
    sh('pkill -u user; rm -rf /home/user/demo /home/user/Dropped /home/user/.config /tmp/linoxs-gui.*; '
       'mkdir -p /home/user/demo/Documents /home/user/demo/Music; cd /home/user/demo; '
       'cp /usr/share/common-licenses/GPL-2 licence.txt; echo hi >notes.txt; chown -R user:user /home/user')
    for f in os.listdir(SHARE):
        os.remove(SHARE + '/' + f)


def mousepad_titles():
    return sh('pgrep -c -x mousepad')


def main():
    setup()

    # The app says which files it opens
    g = Gui('mousepad')
    g.until('Mousepad')
    app = g.do('app').split(';')[0]
    info = plistlib.load(open(app + '/Contents/Info.plist', 'rb'))
    types = info.get('CFBundleDocumentTypes', [{}])[0].get('LSItemContentTypes', [])
    check("Mousepad's app opens text files, for the Dock and Open With", 'public.plain-text' in types and
          info.get('LinoxsOpen') == ['mousepad', '%U'], (types, info.get('LinoxsOpen')))

    # A Mac file in no shared folder: its folder is shared now, at the same
    # path (decision 0023), and the file opened there; what Linux writes is
    # in the Mac's file (test commands split at spaces: a name without one)
    mac = os.path.realpath(tmp) + '/from-mac.txt'
    open(mac, 'w').write('written on the Mac\n')
    other = os.path.realpath(tmp) + '-not-shared'
    os.makedirs(other, exist_ok=True)
    g.do('files mac-board ' + mac)
    over, dropped = g.drop('mac-board')
    a = g.until('from-mac')
    got = sh('cat ' + mac)
    check('a Mac file dropped on Mousepad is opened where it is, its folder shared at the same path',
          dropped == '1' and 'from-mac' in a and got == 'written on the Mac', (over, dropped, a, got))
    open(other + '/secret.txt', 'w').write('secret\n')
    got = sh('mkdir -p /m && LIBMOUNT_FORCE_MOUNT2=always mount -t hostfs none /m -o %s; echo rc=$?; ls /m' % other)
    check('a Mac folder that was not given is refused, also to root in the machine',
          'rc=0' not in got and 'secret' not in got, got)
    os.remove(other + '/secret.txt')
    os.rmdir(other)

    # Where sharing would give too much (the file is right in /tmp, or the
    # home folder): copied into ~/Dropped, as the user, then opened
    loose = '/private/tmp/linoxs-drop-test-%d.txt' % os.getpid()
    open(loose, 'w').write('written on the Mac\n')
    base = os.path.basename(loose)[:-4]
    g.do('files loose-board ' + loose)
    over, dropped = g.drop('loose-board')
    a = g.until(base)
    got = sh('stat -c %%U /home/user/Dropped/%s.txt; cat /home/user/Dropped/%s.txt' % (base, base))
    check('a Mac file right in /tmp is copied into ~/Dropped instead, as the user, and opened',
          dropped == '1' and base in a and got == 'user\nwritten on the Mac', (over, dropped, a, got))
    over, dropped = g.drop('loose-board')
    g.until(base + ' \\(2\\)')
    got = sh('ls /home/user/Dropped')
    check('again: under another name, nothing written over', got.split('\n') == [base + ' (2).txt', base + '.txt'], got)
    os.remove(loose)

    # In a shared folder: the same file, under its path in the machine
    shared = SHARE + '/shared.txt'
    open(shared, 'w').write('shared\n')
    g.do('files shared-board ' + shared)
    over, dropped = g.drop('shared-board')
    a = g.until('shared.txt')
    check('a file in a shared folder is opened where it is, not copied', 'shared.txt' in a and
          'shared.txt' not in sh('ls /home/user/Dropped'), (dropped, a))
    g.close()
    # (with Mousepad gone: it would ask whether to load the changed file)
    sh('pkill -x mousepad')
    got = sh("su user -c 'echo saved >%s.new && mv %s.new %s'; stat -c %%U %s" % (mac, mac, mac, mac))
    check('what Linux saves there, as a new file renamed over it, is in the Mac file, as the user',
          open(mac).read() == 'saved\n' and got == 'user', (open(mac).read(), got))

    # Onto a file manager, which asks what is dragged while still hovering:
    # a file and a folder, whose folders get shared as they are dropped
    mac = os.path.realpath(tmp) + '/for-thunar.txt'
    open(mac, 'w').write('for thunar\n')
    folder = os.path.realpath(tmp) + '/thunar-folder'
    os.makedirs(folder, exist_ok=True)
    open(folder + '/inside.txt', 'w').write('inside\n')
    loose = '/private/tmp/linoxs-loose-%d.txt' % os.getpid()
    open(loose, 'w').write('loose\n')
    t = Gui('thunar', '/home/user/demo')
    t.until('demo')
    t.do('size 0 800 600')
    time.sleep(0.8)
    for board, path, inside, words in (('thunar-board', mac, 'for-thunar.txt', 'for thunar'),
                                       ('thunar-folder', folder, 'thunar-folder/inside.txt', 'inside')):
        t.do('files %s %s' % (board, path))
        over, dropped = t.drop(board, 600, 400)
        end = time.time() + 10
        while (got := sh('cat /home/user/demo/%s 2>&1' % inside)) != words and time.time() < end:
            time.sleep(0.2)
        check('a Mac file or folder dropped into a Thunar folder is copied there: ' + os.path.basename(path),
              dropped == '1' and got == words and os.path.exists(path), (over, dropped, got))
    t.do('files thunar-loose ' + loose)
    over, dropped = t.drop('thunar-loose', 600, 400)
    check('one right in /tmp, which Thunar cannot be told the path of, it does not take', dropped == '0', (over, dropped))
    os.remove(loose)
    t.close()
    sh('pkill -x thunar; rm -rf /home/user/demo/for-thunar.txt /home/user/demo/thunar-folder')

    # A Linux drag that leaves its program's windows: what the Mac's drag has
    t = Gui('thunar', '/home/user/demo')
    t.until('demo')
    t.do('size 0 800 600')
    time.sleep(0.8)
    t.do('move 0 510 110', 'move 0 511 110', 'down')
    for x in range(500, 379, -20):
        t.do('move 0 %d 112' % x)
        time.sleep(0.01)
    time.sleep(0.2)
    t.do('dragout linux-board')
    a = t.until(r'\S', 5, 'dragged')
    t.do('up')
    check("a file dragged out of Thunar is a promise for the Finder, with what Linux programs read",
          a.startswith('promise ') and 'org.linoxs.drag' in a, a)
    got = subprocess.run(['osascript', '-l', 'JavaScript', '-e',
                          'ObjC.import("AppKit"); var p = $.NSPasteboard.pasteboardWithName("linux-board");'
                          'var d = p.propertyListForType("org.linoxs.drag"); '
                          '$.NSString.alloc.initWithDataEncoding(d.objectForKey("mimes").objectForKey("text/uri-list"), 4).js'],
                         capture_output=True, text=True).stdout.strip()
    check('it carries the file as Linux knows it', got.startswith('file:///home/user/demo/licence.txt'), got)
    out = tmp + '/notes-out.txt'
    a = t.do('copyout /home/user/demo/notes.txt ' + out)
    check('a promise kept: the file copied out to the Mac', a == '1' and open(out).read() == 'hi\n', a)
    t.close()

    # Onto another Linux program, which has its own Mac app: no copy
    m = Gui('mousepad')
    m.until('Mousepad')
    over, dropped = m.drop('linux-board')
    a = m.until('licence')
    check("dropped on Mousepad, another program's window: it opens Thunar's file itself",
          dropped == '1' and 'licence' in a and not sh('ls /home/user/Dropped | grep licence'), (over, dropped, a))

    # As from the Dock or Open With, with the program running
    other = tmp + '/docked.txt'
    open(other, 'w').write('docked\n')
    m.do('open ' + other)
    a = m.until('docked')
    check('a file opened from the Dock goes to the running program', 'docked' in a and mousepad_titles() == '1',
          (a, mousepad_titles()))
    m.close()

    # And when it starts the app: the program starts with the file, no empty window first
    linoxs('env', 'stop', NAME)
    linoxs('env', 'start', NAME)
    l = Launched(app, other)
    a = l.until('docked')
    time.sleep(1)
    a = l.do('windows')
    check('a file dropped on the Dock starts the program with it, in one window',
          'docked' in a and a.count('window') == 1, (a, open(l.err).read()))
    l.do('close 0')
    l.p.wait(15)

    linoxs('env', 'stop', NAME)
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

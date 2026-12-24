#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""linoxs gui: real Linux programs in windows, without showing any.

The window program (LINOXS_WINDOW_TEST) takes commands in place of the Mac's
mouse and keyboard, runs them through the same functions, and uses a clipboard
of its own. The environment "windows" is made the first time (it needs the
network) and kept in the test store.

  LINOXS_HOME=STORE tools/window/window-test.py [--systemd]

With --systemd: what differs where systemd runs (decision 0016), in a copy of
that environment, which is made the first time and kept too.
"""
import base64, os, plistlib, re, struct, subprocess, sys, tempfile, time, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
SYSTEMD = '--systemd' in sys.argv
NAME = 'systemd-windows' if SYSTEMD else 'windows'
tmp = tempfile.mkdtemp(prefix='linoxs-window-')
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

    def __init__(self, *prog, user='user'):
        Gui.n += 1
        fifo = '%s/%d' % (tmp, Gui.n)
        os.mkfifo(fifo)
        self.err = open(fifo + '.err', 'w+')
        self.p = subprocess.Popen([LINOXS, 'gui', '-u', user, NAME, *prog], stdin=subprocess.DEVNULL,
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
        """Ask until the answer matches."""
        end = time.time() + seconds
        while True:
            a = self.do(cmd)
            if re.search(pattern, a) or time.time() > end or self.p.poll() is not None:
                return a
            time.sleep(0.02)

    def keys(self, text):
        """With the codes of an ANSI keyboard."""
        codes = dict(zip('asdfhgzxcv', range(10)))
        codes.update({'b': 11, 'q': 12, 'w': 13, 'e': 14, 'r': 15, 'y': 16, 't': 17, 'o': 31, 'u': 32, 'i': 34,
                      'p': 35, 'l': 37, 'j': 38, 'k': 40, 'n': 45, 'm': 46, ' ': 49, '/': 44, '.': 47, '\n': 36})
        for c in text:
            self.do('key %d' % codes[c])

    def picture(self, n=0):
        path = '%s/shot.png' % tmp
        self.do('shot %d %s' % (n, path))
        return png(path)

    def end(self, seconds=15):
        try:
            return self.p.wait(seconds)
        except subprocess.TimeoutExpired:
            self.p.terminate()
            return 'still running'


def png(path):
    """(width, height, rows of RGBA); the filters that PNG has"""
    b = open(path, 'rb').read()
    at, data = 8, b''
    while at < len(b):
        n, kind = struct.unpack('>I4s', b[at:at + 8])
        if kind == b'IHDR':
            w, h = struct.unpack('>II', b[at + 8:at + 16])
        elif kind == b'IDAT':
            data += b[at + 8:at + 8 + n]
        at += n + 12
    raw, rows, last = zlib.decompress(data), [], bytes(w * 4)
    for y in range(h):
        f, r = raw[y * (w * 4 + 1)], bytearray(raw[y * (w * 4 + 1) + 1:(y + 1) * (w * 4 + 1)])
        for i in range(w * 4) if f else ():
            a, u, c = r[i - 4] if i > 3 else 0, last[i], last[i - 4] if i > 3 else 0
            p = a + u - c
            q = min((abs(p - a), 0, a), (abs(p - u), 1, u), (abs(p - c), 2, c))[2]
            r[i] = (r[i] + (a, u, (a + u) // 2, q)[f - 1]) & 255
        rows.append(bytes(r))
        last = rows[-1]
    return w, h, rows


class Launched(Gui):
    """As from the Dock: the program's Mac app, started by macOS."""

    def __init__(self, app):
        Gui.n += 1
        fifo = '%s/%d' % (tmp, Gui.n)
        os.mkfifo(fifo)
        open(fifo + '.out', 'w').close()
        self.err = open(fifo + '.err', 'w+')
        # -W: open ends when the app does
        self.p = subprocess.Popen(['open', '-n', '-g', '-W', '--env', 'LINOXS_WINDOW_TEST=' + fifo, '--env', 'LINOXS_WINDOW_SCALE=2',
                                   '--stdout', fifo + '.out', '--stderr', fifo + '.err', app])
        self.out = open(fifo + '.out')
        fd = os.open(fifo, os.O_RDWR)		# does not wait for an app that fails
        self.f = os.fdopen(fd, 'w')

    def do(self, *cmds):
        a = ''
        for c in cmds:
            self.f.write(c + '\n')
            self.f.flush()
            a, end = '', time.time() + 15
            while not a.endswith('\n') and time.time() < end and self.p.poll() is None:
                a += self.out.readline()
                if not a:
                    time.sleep(0.01)
        return a.strip()

    def said(self):
        return open(self.err.name).read()


def apps():
    """The Mac's apps for the programs"""
    home = os.environ.get('LINOXS_HOME', os.path.expanduser('~/.linoxs'))
    at = '%s/envs/%s/apps' % (home, NAME)

    g = Gui('thunar', '/home/user/demo')
    g.until('demo')
    a = g.do('app')
    check('Thunar runs as a Mac app with its name', a == os.path.realpath(at) + '/Thunar File Manager.app; Thunar File Manager', a)
    a = g.do('dock')
    check("the Dock's menu has its actions", a == 'New Window; Home; Computer; Trash', a)
    g.do('dock 1')
    a = g.until('user - Thunar')
    check('"Home" opens another window of the same program', 'user - Thunar' in a and 'demo' in a and
          sh('pgrep -c -x -i thunar') == '1', (a, sh('pgrep -a -i thunar')))
    g.do('close 0', 'close 0')
    g.end()
    g = Gui('nautilus', '/home/user/demo')
    g.until('demo')
    g.do('dock 0')
    a = g.until('Home')
    check('Nautilus opens a new window from its Dock menu', 'Home' in a and 'demo' in a, a)
    g.do('close 0', 'close 0')
    g.end()

    app = at + '/Thunar File Manager.app'
    linoxs('env', 'stop', NAME)
    t = time.time()
    g = Launched(app)
    a = g.until('Thunar', 30)
    check('started as from the Dock, with its environment stopped (%.0f ms)' % ((time.time() - t) * 1000), 'user - Thunar' in a, (a, g.said()))
    g.do('close 0')
    check('and it ends with its window', g.end() == 0, g.said())

    plist = app + '/Contents/Info.plist'
    info = plistlib.load(open(plist, 'rb'))
    now = info['LinoxsWindow']
    info['LinoxsWindow'] = 'an older one'
    plistlib.dump(info, open(plist, 'wb'))
    g = Launched(app)
    a = g.until('Thunar', 30)
    g.do('close 0')
    g.end()
    info = plistlib.load(open(plist, 'rb'))
    check('an app of an older linoxs renews itself', 'Thunar' in a and info['LinoxsWindow'] == now and
          subprocess.run(['codesign', '-v', app], capture_output=True).returncode == 0, (a, g.said(), info['LinoxsWindow']))

    linoxs('env', 'stop', NAME)
    r = linoxs('env', 'rename', NAME, NAME + '-2')
    g = Launched(app.replace('/%s/' % NAME, '/%s-2/' % NAME))
    a = g.until('Thunar', 30)
    check("an app still works when its environment has another name", 'Thunar' in a, (a, g.said(), r.stderr))
    g.do('close 0')
    g.end()
    linoxs('env', 'stop', NAME + '-2')
    linoxs('env', 'rename', NAME + '-2', NAME)
    linoxs('env', 'start', NAME)

    info['LinoxsProgram'] = ['no-such-program']
    plistlib.dump(info, open(plist, 'wb'))
    g = Launched(app)
    g.end()
    check('an app whose program is gone says why', 'no-such-program' in g.said(), g.said())
    g = Gui('thunar')		# makes it anew
    g.until('Thunar')
    g.do('close 0')
    g.end()
    check('and the next linoxs gui puts it right', plistlib.load(open(plist, 'rb'))['LinoxsProgram'] == ['thunar'])


def spotlight():
    """linoxs apps: all programs as Mac apps in a folder that Spotlight looks in (here: another one)"""
    top = tmp + '/Linux'
    os.environ['LINOXS_APPS'] = top
    two = NAME + '-2'
    ls = lambda name=NAME: sorted(os.listdir('%s/%s' % (top, name))) if os.path.isdir('%s/%s' % (top, name)) else []
    info = lambda app, name=NAME: plistlib.load(open('%s/%s/%s.app/Contents/Info.plist' % (top, name, app), 'rb'))

    linoxs('env', 'rm', '-f', two)
    linoxs('apps', '--rm', NAME)
    r = linoxs('apps', '-u', 'user', NAME)
    a = ls()
    check('linoxs apps makes an app for each program', r.returncode == 0 and
          {'Files.app', 'Kate.app', 'Mousepad.app', 'Thunar File Manager.app'} <= set(a), (r.stderr, a))
    check('but not for those without windows of their own', not [x for x in a if 'Vim' in x or 'Settings Daemon' in x], a)
    check('signed, with their icons', all(
        subprocess.run(['codesign', '-v', '%s/%s/%s' % (top, NAME, x)], capture_output=True).returncode == 0 for x in a) and
        os.path.getsize('%s/%s/Kate.app/Contents/Resources/icon.icns' % (top, NAME)) > 1000)

    linoxs('env', 'stop', NAME)
    g = Launched('%s/%s/Mousepad.app' % (top, NAME))
    a = g.until('Mousepad', 30)
    check('one of them starts, with its environment stopped', 'Mousepad' in a, (a, g.said()))
    g.do('close 0')
    g.end()

    linoxs('env', 'start', NAME)
    before = open('%s/%s/Mousepad.app/Contents/Info.plist' % (top, NAME), 'rb').read()
    g = Gui('mousepad', user='root')
    g.until('Mousepad')
    a = g.do('app')
    g.do('close 0')
    g.end()
    check('linoxs gui uses the same app, and leaves its options', a.startswith(os.path.realpath(top)) and
          before == open('%s/%s/Mousepad.app/Contents/Info.plist' % (top, NAME), 'rb').read(), a)

    entry = '/usr/share/applications/linoxs-test.desktop'
    r = linoxs('env', 'run', NAME, 'sh', '-c', "printf '[Desktop Entry]\\nType=Application\\nName=Just/Installed\\nExec=foot -a x\\n' >" + entry)
    check('a program that is installed gets its app', 'Just-Installed.app' in ls() and '1 new' in r.stderr, (r.stderr, ls()))
    r = linoxs('env', 'run', NAME, 'true')
    check('nothing is done if nothing changed', r.stderr == '', r.stderr)
    r = linoxs('env', 'run', NAME, 'rm', entry)
    check('and loses it when it is removed', 'Just-Installed.app' not in ls() and '1 gone' in r.stderr, (r.stderr, ls()))

    linoxs('env', 'stop', NAME)
    linoxs('copy', NAME, two)
    r = linoxs('apps', '-u', 'user', two)
    a = ls(two)
    check("another environment's has its name added", 'Kate (%s).app' % two in a and 'Kate.app' in ls(), (r.stderr, a))
    linoxs('env', 'stop', two)
    r = linoxs('env', 'rename', two, NAME + '-3')
    a = ls(NAME + '-3')
    check('renaming it renames them', 'Kate (%s-3).app' % NAME in a and not ls(two), (r.stderr, a))
    g = Launched('%s/%s-3/Mousepad (%s-3).app' % (top, NAME, NAME))
    a = g.until('Mousepad', 30)
    check('and they still start', 'Mousepad' in a, (a, g.said()))
    g.do('close 0')
    g.end()
    keep = tmp + '/left.app'
    subprocess.run(['cp', '-cR', '%s/%s-3/Mousepad (%s-3).app' % (top, NAME, NAME), keep])
    open('%s/%s-3/mine.txt' % (top, NAME), 'w').close()
    linoxs('env', 'stop', NAME + '-3')
    linoxs('env', 'rm', '-f', NAME + '-3')
    check('removing it removes them, and nothing else', ls(NAME + '-3') == ['mine.txt'] and 'Kate.app' in ls(), ls(NAME + '-3'))
    g = Launched(keep)
    g.end()
    check('one that was moved away says that its environment is gone', 'not there any more' in g.said(), g.said())
    os.remove('%s/%s-3/mine.txt' % (top, NAME))
    os.rmdir('%s/%s-3' % (top, NAME))
    r = linoxs('apps', '--rm', NAME)
    check('linoxs apps --rm removes them all', r.returncode == 0 and not os.path.exists(top), r.stderr)
    del os.environ['LINOXS_APPS']
    linoxs('env', 'start', NAME)


def x11():
    """Programs that know only X11, through Xwayland, which starts by itself"""
    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'Demo.java')) as f:
        subprocess.run([LINOXS, 'env', 'exec', '-i', NAME, 'sh', '-c', 'mkdir -p /opt/x && cd /opt/x && cat >Demo.java.new && '
                        '{ cmp -s Demo.java Demo.java.new || { mv Demo.java.new Demo.java && javac Demo.java; }; }'], stdin=f)

    g = Gui('foot')
    g.until('window')
    check('a Wayland program does not start Xwayland', sh('pgrep -c Xwayland') == '0')
    g.do('close 0')
    g.end()

    sh('rm -f /home/user/clip /home/user/typed')
    t = time.time()
    g = Gui('sh', '-c', 'xterm -e sh -c "$0"; exit 3', 'until [ "$(timeout 1 xclip -o -selection clipboard)" = "from the Mac é" ]; do sleep 0.1; done 2>/dev/null; '
            'printf "from X11 ü" | xclip -i -selection clipboard; read l; echo "$l" >typed')
    first = g.until('window')
    ms = (time.time() - t) * 1000
    time.sleep(0.5)
    a = g.do('windows')
    size = lambda a: tuple(map(int, (re.findall(r'(\d+)x(\d+)', a) or [(0, 0)])[0]))
    check('xterm opens (%.0f ms), and at once in its size, text as large as on the Mac' % ms,
          ' bar ' in a and size(a) == size(first) and 550 < size(a)[0] < 800, (first, a))
    g.do('copy from the Mac é')
    a = g.until('X11', cmd='text')
    check("the clipboard is the Mac's, both ways", a == 'from X11 ü', a)
    g.keys('hello\n')
    check('it gets the keyboard, and its exit status is passed on', g.end() == 3 and sh('cat /home/user/typed') == 'hello', (g.p.returncode, sh('cat /home/user/typed')))

    g = Gui('java', '-cp', '/opt/x', 'Demo')
    a = g.until('Swing demo')
    g.do('size 0 600 400')
    end = time.time() + 8
    while time.time() < end:		# the text's white reaches as far as the window does
        p = g.picture()
        if p[:2] == (1200, 800) and p[2][600][1100 * 4:1100 * 4 + 3] == b'\xff\xff\xff':
            break
        time.sleep(0.05)
    else:
        a += ', drawn for another size'
    check('a Java (Swing) program opens and takes another size', 'Swing demo' in a and 'drawn' not in a, (a, p[:2]))
    g.do('move 0 20 10', 'move 0 21 10', 'down', 'up')
    end = time.time() + 5			# this menu is inside the window
    while time.time() < end and g.picture()[2][40][20 * 4:20 * 4 + 3] != b'\xee\xee\xee' and g.picture()[2][60][8:11] == b'\xff\xff\xff':
        time.sleep(0.05)
    g.do('move 0 21 32', 'move 0 22 33', 'down', 'up')
    a = g.until('Message', 8)
    check('its menu works, and opens a dialog', 'window' in a and 'Message' in a, a)
    time.sleep(0.3)		# a person's; that it has the keyboard at all: docs/upstream-bugs.md, 21
    g.do('key 36')
    a = g.until(r'^[^;]*$', 5)
    check('Return closes the dialog', 'Message' not in a, a)
    g.do('close 0')
    check('and it ends with its window', g.end() == 0, g.p.returncode)

    for i in range(4):		# a click as a menu closes ended them all: docs/upstream-bugs.md, 20
        g = Gui('gperiodic')
        g.until('GPeriodic')
        g.do('move 0 14 9', 'move 0 15 10', 'down', 'up')
        a = g.until('popup')
        g.do('key 53', 'move 0 46 9', 'move 0 47 10', 'down', 'up')
        g.until('popup')
        g.do('move 1 20 12', 'move 1 21 13', 'down', 'up')
        time.sleep(0.2)
        b = g.do('windows')
        g.do('close 0')
        g.end(5)
        said = open(g.err.name).read()
        if 'popup' not in a or 'has ended' in said:
            break
    check('a GTK 2 program: its menus are windows of their own, and quick clicks do no harm', 'popup' in a and 'has ended' not in said, (a, b, said[-300:]))

    g, h = Gui('xterm'), Gui('xterm')
    a, b = g.until('window'), h.until('window')
    n = sh('pgrep -c Xwayland')
    check('two at once have an Xwayland each', 'window' in a and 'window' in b and n == '2', (a, b, n))
    for k in g, h:
        k.do('close 0')
        k.end()
    a = sh('pgrep -a Xwayland; ls /tmp/.X11-unix; ls -d /tmp/linoxs-gui.*')
    check('nothing of it stays', re.fullmatch(r"ls: cannot access '/tmp/linoxs-gui.*", a) is not None, a)

    g = Gui('sh', '-c', 'xterm & sleep 0.3')
    a = g.until('window')
    time.sleep(1)
    a = g.do('windows')
    check('a program in the background keeps its window', 'window' in a, a)
    g.do('close 0')
    g.end()

    sh('mkdir -p /opt/without && ln -sf /usr/bin/xterm /opt/without/')
    r = linoxs('gui', '-u', 'user', '-e', 'PATH=/opt/without', NAME, 'xterm', env=dict(os.environ, LINOXS_WINDOW_TEST='/dev/null'))
    check('without Xwayland it says what is missing', 'the package xwayland' in r.stderr and r.returncode == 1, (r.returncode, r.stderr))


def menus():
    """Programs' own menus in the Mac's menu bar: shared by Qt, by GTK itself, and by GTK's module"""
    for prog, name, bar, way in (
            ('pcmanfm-qt', 'PCManFM-Qt File Manager', 'File; Edit; View; Go; Bookmarks; Tools; Window; Help', 'Qt'),
            ('mousepad', 'Mousepad', 'File; Edit; Search; View; Document; Window; Help', 'GTK'),
            ('thunar', 'Thunar File Manager', 'File; Edit; View; Go; Bookmarks; Window; Help', "GTK's module")):
        g = Gui(prog)
        g.until('window')
        a = g.until('Help', 8, 'menu')
        check("%s: its menus are in the Mac's menu bar (%s)" % (prog, way), a == name + '; ' + bar, a)
        a = g.until('New Window', 5, 'menu File/')
        check('%s: what is in File' % prog, 'New Window' in a and 'Close Window' in a, a)
        a = g.do('menu File/New Window')
        a += ' ' + g.until('window.*; *window', 8)
        check('%s: "New Window" opens one' % prog, a.count('window') == 2, a)
        a = g.until('Help', 5, 'menu')
        check('%s: the new one has its menus too' % prog, a == name + '; ' + bar, a)
        g.do('close 1', 'close 0')
        check('%s ends' % prog, g.end() == 0, g.p.returncode)

    g = Gui('pcmanfm-qt', '/home/user/demo')
    g.until('demo')
    g.until('Help', 8, 'menu')
    a = g.until('Blank File', 5, 'menu File/Create New/')
    check('a menu that is filled when it opens', 'Blank File' in a, a)
    a = [g.until('Show Hidden', 5, 'menu View/'), g.do('menu View/Show Hidden'), g.until(r'\*Show Hidden', 5, 'menu View/')]
    check('a tick follows what is chosen', '*Show Hidden' not in a[0] and a[1] == 'ok' and '*Show Hidden' in a[2], a)
    g.do('close 0')
    g.end()

    g = Gui('kate')
    g.until('window')
    a = g.until('Help', 8, 'menu')
    check('kate, which goes into the background, opens with its menus', a.startswith('Kate; File; Edit;'), a)
    g.do('close 0')
    g.end()

    g = Gui('nautilus', '/home/user/demo')
    g.until('demo')
    a = g.do('menu'), g.do('menu Edit/')
    check('a program without menus has Edit', a == ('Files; Edit; Window', 'Undo z; Redo z; -; Cut x; Copy c; Paste v; Select All a'), a)
    g.do('close 0')
    g.end()

    g = Gui('foot', 'sh', '-c', 'cat >/home/user/typed')
    g.until('window')
    time.sleep(0.3)
    g.do('copy from the menu', 'menu Edit/Paste')
    time.sleep(0.3)
    g.do('copy , and by key', 'key 9 cmd')
    time.sleep(0.3)
    g.keys('\n')
    g.do('key 2 cmd')
    g.end()
    got = sh('cat /home/user/typed')
    check('Paste from the Edit menu and with Cmd-V, in a terminal', got == 'from the menu, and by key', repr(got))


def desktop():
    """Links open on the Mac; notifications are the Mac's (here: kept by linoxs-window, not shown)"""
    g = Gui('mousepad')
    g.until('window')
    env = sh("tr '\\0' '\\n' </proc/$(pgrep -u user -x mousepad)/environ | grep -E '^(XDG_|DBUS|BROWSER|WAYLAND|HOME)' | sed \"s/'//g; s/=\\(.*\\)/='\\1'/\" | tr '\\n' ' '")

    def user(cmd):
        r = linoxs('env', 'exec', '-u', 'user', NAME, 'sh', '-c', 'export %s; %s' % (env, cmd))
        return (r.stdout + r.stderr).strip()
    a = user('gio open https://example.org/a?b=c%20d; gio mime x-scheme-handler/https | head -1; xdg-open mailto:me@example.org')
    b = g.until('mailto', 5, 'opened')
    check('links open on the Mac: by GLib, by xdg-open', b == 'https://example.org/a?b=c%20d mailto:me@example.org', (a, b))
    user('for i in file:///etc/passwd /Applications/Calculator.app ssh://x javascript:1 x-apple.systempreferences: "$(printf %05000d 1)"; do $BROWSER "$i"; done; '
         'for i in 1 2 3 4 5 6 7 8 9; do $BROWSER http://many/$i; done')
    b = g.until('many/3', 5, 'opened')
    time.sleep(.2)
    b = g.do('opened')
    check('nothing but web and mail, and no flood of them', b.split()[2:] == ['http://many/%d' % i for i in (1, 2, 3)], b)

    call = 'gdbus call --session --dest org.freedesktop.Notifications --object-path /org/freedesktop/Notifications --method org.freedesktop.Notifications.'
    a = user(call + 'GetServerInformation; ' + call + 'GetCapabilities')
    check('a notification service is there', "'linoxs'" in a and "'actions'" in a, a)
    a = user(call + """Notify Build 0 '' 'Done: 3 < 4' 'It took 5 s' '["default", "", "log", "Show Log"]' '{"urgency": <byte 1>}' 5000; """ +
             call + "Notify mousepad 0 '' Saved '' '[]' '{}' -- -1")
    b = g.do('notes')
    check('two notifications', b == '1 [Build] Done: 3 < 4: It took 5 s (default,,log,Show Log); 2 [] Saved:  ()', (a, b))
    p = subprocess.Popen([LINOXS, 'env', 'exec', '-u', 'user', NAME, 'sh', '-c', 'export %s; timeout 3 gdbus monitor --session --dest org.freedesktop.Notifications' % env],
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True)
    p.stdout.readline(), p.stdout.readline()
    g.do('note 1 log', 'note 2')
    user(call + "Notify x 7 '' Again '' '[]' '{}' 0; " + call + 'CloseNotification 7')
    a = p.communicate()[0]
    check('the program hears what was chosen, and that they are closed', all(x in a for x in
          ("ActionInvoked (uint32 1, 'log')", 'NotificationClosed (uint32 1, uint32 2)', 'NotificationClosed (uint32 2, uint32 2)',
           'NotificationClosed (uint32 7, uint32 3)')) and a.count('ActionInvoked') == 1, a)
    check('none are left', g.do('notes') == '', g.do('notes'))
    g.do('close 0')
    g.end()


def shared():
    """With systemd, all windows of a user have one login: one D-Bus, one systemd --user"""
    a, b = Gui('pcmanfm-qt'), Gui('kate')
    a.until('window'), b.until('window')
    m = a.until('Help', 8, 'menu'), b.until('Help', 8, 'menu')
    check('two Qt programs on one D-Bus, each with its own menus', m[0].startswith('PCManFM-Qt') and m[1].startswith('Kate; File'), m)
    buses = sh('for p in $(pgrep -u user -x "pcmanfm-qt|kate"); do tr "\\0" "\\n" </proc/$p/environ | grep ^DBUS_SESSION; done | sort | uniq -c')
    check('it is one', re.fullmatch(r'2 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/\d+/bus', buses.strip()), buses)
    # one by one: those of programs that have just ended may go meanwhile
    s = sh('for i in $(loginctl --no-legend --no-pager | awk \'/ user /{print $1}\'); do loginctl show-session -p Type --value $i 2>/dev/null; done | grep -c wayland')
    check('loginctl lists both', s.strip() == '2', s)
    a.do('close 0')
    a.end()
    c = Gui('pcmanfm-qt')
    c.until('window')
    m = c.until('Help', 8, 'menu'), b.do('menu')
    check('the first one has gone: menus go on, also for a new one', m[0].startswith('PCManFM-Qt') and m[1].startswith('Kate; File'), m)
    for g in (b, c):
        g.do('close 0')
        g.end()

    a = Gui('nautilus', '/home/user/demo')
    a.until('demo')
    b = Gui('nautilus', '--new-window', '/usr')
    r = b.end()
    w = a.until('window.*; *window', 8)
    check('a second nautilus is the first one: it opens a window there, and ends', r == 0 and w.count('window') == 2, (r, w))
    r = linoxs('env', 'run', '-u', 'user', NAME, 'systemd-run', '--user', '--wait', '-q', 'sh', '-c', 'echo $WAYLAND_DISPLAY >/tmp/wd')
    check('what the user\'s systemd starts has the display too', sh('cat /tmp/wd').startswith('/tmp/linoxs-gui.'), (r.stderr, sh('cat /tmp/wd')))
    a.do('close 1', 'close 0')
    check('it ends with its windows', a.end() == 0, a.p.returncode)


def portals():
    """Where xdg-desktop-portal-gtk is installed"""
    if not sh('ls /usr/libexec/xdg-desktop-portal-gtk 2>/dev/null'):
        sh('apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends xdg-desktop-portal xdg-desktop-portal-gtk')
        linoxs('env', 'stop', NAME)
        linoxs('env', 'start', '--init', 'systemd', NAME)
    g = Gui('mousepad')
    g.until('window')

    def portal(what):
        r = linoxs('env', 'run', '-u', 'user', NAME, 'sh', '-c', 'gdbus call --session --dest org.freedesktop.portal.Desktop --object-path '
                   '/org/freedesktop/portal/desktop --method org.freedesktop.portal.' + what)
        return r.stdout + r.stderr
    a = portal("OpenURI.OpenURI '' https://portal.example/x '{}'"), g.until('portal', 8, 'opened')
    check('a link through the portal', a[1] == 'https://portal.example/x', a)
    g.do('close 0')
    g.end()
    g = Gui('mousepad')
    g.until('window')
    a = portal("OpenURI.OpenURI '' https://portal.example/y '{}'"), g.until('portal', 8, 'opened')
    check('and from a portal that was there before the window', a[1] == 'https://portal.example/y', a)
    a = portal("""Notification.AddNotification n1 "{'title': <'From a portal'>, 'body': <'b'>}" """), g.until('portal', 8, 'notes')
    check('a notification through the portal', 'From a portal: b' in a[1], a)
    a = portal("FileChooser.OpenFile '' 'Pick one' '{}'"), g.until('Pick one', 8)
    check("the portal's file chooser opens as a window", 'Pick one' in a[1], a)
    g.do('close 1', 'close 0')
    g.end()


def icon(g):
    path = tmp + '/icon.png'
    g.do('icon ' + path)
    return open(path, 'rb').read()


def middle_of(path):
    """The RGBA of a PNG's middle pixel"""
    p = png(path)
    return p[2][p[1] // 2][p[0] // 2 * 4:p[0] // 2 * 4 + 4]


def colours(pic):
    s = set()
    for r in pic[2][::4]:
        s.update(r[i:i + 3] for i in range(0, len(r), 16))
    return len(s)


def leftovers():
    """What is still there of the user's programs, and how long it took to go"""
    t = time.time()
    while True:
        left = sh('pgrep -u user -l; ls -d /tmp/linoxs-gui.* 2>/dev/null')
        ms = (time.time() - t) * 1000
        if not left or ms > 5000:
            return left, ms
        time.sleep(0.02)


def setup():
    if SYSTEMD and NAME not in linoxs('ls').stdout.split():
        print('making the environment (once)', flush=True)
        r = linoxs('copy', 'windows', NAME)
        r = r.returncode or linoxs('env', 'run', NAME, 'sh', '-c', 'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get '
                                   'install -y -qq systemd-sysv dbus libpam-systemd dbus-user-session').returncode
        linoxs('env', 'stop', NAME)
        if r:
            sys.exit('cannot make the environment (it is a copy of "windows", which has to be there and stopped)')
    if NAME not in linoxs('ls').stdout.split():
        print('making the environment (once)', flush=True)
        r = linoxs('env', 'new', NAME, '--image', 'debian:13', '--size', '20G')
        r = r.returncode or linoxs('env', 'run', NAME, 'sh', '-c', 'apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get '
                                   'install -y -qq --no-install-recommends thunar nautilus pcmanfm-qt qt6-wayland foot '
                                   'mousepad kate appmenu-gtk3-module wl-clipboard dbus adwaita-icon-theme librsvg2-common shared-mime-info gvfs '
                                   'fonts-dejavu-core wayland-utils && useradd -m -s /bin/bash user').returncode
        if r:
            sys.exit('cannot make the environment')
    linoxs('env', 'start', *(['--init', 'systemd'] if SYSTEMD else []), NAME)
    if sh('command -v kate mousepad; ls /usr/lib/*/gtk-3.0/modules/libappmenu-gtk-module.so').count('/') < 8:	# made before the menus
        sh('apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends '
           'mousepad kate appmenu-gtk3-module')
    if sh('command -v Xwayland xterm xclip gperiodic java javac').count('/') < 6:	# before X11
        sh('apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends '
           'xwayland xterm xclip gperiodic default-jre default-jdk-headless')
    if not sh('command -v xdg-open'):	# before links
        sh('apt-get update -qq && DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends xdg-utils')
    sh('pkill -u user; rm -rf /home/user/demo /home/user/.config /home/user/.local /tmp/linoxs-gui.*; '
       'mkdir -p /home/user/demo/Documents /home/user/demo/Music; cd /home/user/demo; '
       'cp /usr/share/common-licenses/GPL-2 licence.txt; echo hi >notes.txt; chown -R user:user /home/user')


def main():
    setup()
    if SYSTEMD:
        shared()
        menus()
        desktop()
        portals()
        linoxs('env', 'stop', NAME)
        print('%d failed' % failed)
        return failed != 0
    icons = {}

    for prog, title, bar in (('thunar', 'demo', True), ('nautilus', 'demo', False), ('pcmanfm-qt', 'demo', True)):
        t = time.time()
        g = Gui(prog, '/home/user/demo')
        a = g.until(title)
        ms = (time.time() - t) * 1000
        check('%s opens (%.0f ms), %s title bar' % (prog, ms, "the Mac's" if bar else 'its own'),
              title in a and (' bar ' in a) == bar, a)
        time.sleep(0.5)
        p = g.picture()
        check('%s: a picture with content, at twice the size' % prog, colours(p) > 20 and p[0] > 1000, (p[0], colours(p)))
        g.do('size 0 900 650')
        a = g.until(r'900x650')
        time.sleep(0.3)
        p = g.picture()
        edge = {r[-400:-396] for r in p[2][200:1200:50]}
        check('%s takes another size' % prog, '900x650' in a and p[:2] == (1800, 1300) and len(edge) < 4 and
              b'\0\0\0\0' not in edge and b'\x80\x80\x80\xff' not in edge, (a, p[:2], edge))
        icons[prog] = icon(g)
        g.do('close 0')
        check('%s ends when its window is closed' % prog, g.end() == 0, g.p.returncode)

    g = Gui('foot', '--app-id=nobody-knows-this')
    g.until('window')
    time.sleep(0.3)
    icons['none'] = icon(g)
    g.do('close 0')
    g.end()
    check("the Dock has each program's own icon, and one for those without",
          len(set(icons.values())) == 4 and min(map(len, icons.values())) > 2000, {k: len(v) for k, v in icons.items()})

    # A window's own icon (xdg-toplevel-icon-v1), with an app id nobody knows:
    # a name in the themes, then a picture (red, tools/window/icon-client.c)
    if not sh('ls /usr/local/bin/icon-client 2>/dev/null'):
        linoxs('env', 'cp', os.path.dirname(os.path.abspath(__file__)) + '/icon-client.c', NAME + ':/tmp/icon-client.c')
        sh('command -v wayland-scanner gcc >/dev/null || { apt-get update -qq && DEBIAN_FRONTEND=noninteractive '
           'apt-get install -y -qq --no-install-recommends gcc libc6-dev libwayland-dev libwayland-bin wayland-protocols; }; '
           'cd /tmp && P=/usr/share/wayland-protocols && '
           'for x in stable/xdg-shell/xdg-shell staging/xdg-toplevel-icon/xdg-toplevel-icon-v1; do '
           'wayland-scanner client-header $P/$x.xml ${x##*/}-client-protocol.h && wayland-scanner private-code $P/$x.xml ${x##*/}.c; done && '
           'gcc -O -I. -o /usr/local/bin/icon-client icon-client.c xdg-shell.c xdg-toplevel-icon-v1.c -lwayland-client')
    g = Gui('/usr/local/bin/icon-client', 'name', 'org.xfce.thunar')
    g.until('icon-client')
    time.sleep(1)
    named = icon(g)
    g.do('close 0')
    g.end()
    g = Gui('/usr/local/bin/icon-client', 'pixels')
    g.until('icon-client')
    time.sleep(1)
    icon(g)
    middle = middle_of(tmp + '/icon.png')
    g.do('close 0')
    g.end()
    check("a window's own icon in the Dock: by name, and as a picture",
          named != icons['none'] and len(named) > 2000 and middle[0] > 200 and middle[1] < 90 and middle[2] < 90, (len(named), bytes(middle)))

    g = Gui('thunar', '/home/user/demo')
    g.until('demo')
    g.do('size 0 800 600')
    time.sleep(0.8)
    g.do('move 0 500 450', 'move 0 501 450', 'down right', 'up right')
    a = g.until('popup')
    check('a right click opens a menu, a window of its own', 'popup' in a, a)
    time.sleep(0.3)
    g.do('key 53')
    a = g.until(r'^[^;]*$')
    check('Escape closes it', 'popup' not in a, a)
    g.do('move 0 510 110', 'move 0 511 110', 'down')
    for x in range(500, 239, -20):
        g.do('move 0 %d 112' % x)
        time.sleep(0.01)
    time.sleep(0.2)
    g.do('move 0 239 110', 'up')
    for _ in range(50):
        files = sh('cd /home/user/demo; ls Documents')
        if files:
            break
        time.sleep(0.1)
    check('a file dragged onto a folder moves there', files == 'licence.txt', files)
    time.sleep(0.5)
    g.do('move 0 240 110', 'move 0 239 110', 'down', 'up', 'down', 'up')
    a = g.until('Documents')
    check('a double click opens a folder', 'Documents' in a, a)
    g.do('close 0')
    g.end()

    apps()
    spotlight()
    x11()
    menus()
    desktop()

    g = Gui('foot', 'sh', '-c', 'cat >/home/user/typed')
    g.until('window')
    time.sleep(0.3)
    g.keys('hello world.')
    g.do('key 4 shift')
    g.do('copy café from the Mac', 'key 8 shift cmd')	# foot: Ctrl-Shift-C, nothing selected
    time.sleep(0.2)
    g.do('key 9 shift cmd')				# Ctrl-Shift-V
    time.sleep(0.3)
    g.keys('\n')
    g.do('key 2 cmd')					# Ctrl-D
    check('a terminal ends with its program', g.end() == 0, g.p.returncode)
    got = sh('cat /home/user/typed')
    check("typing, capitals and the Mac's clipboard", got == 'hello world.Hcafé from the Mac', repr(got))

    # Pictures, both ways (G.10): two small PNGs, made here
    def png(rgb):
        raw = b''.join(b'\0' + bytes(rgb) * 8 for _ in range(8))
        part = lambda k, d: struct.pack('>I', len(d)) + k + d + struct.pack('>I', zlib.crc32(k + d))
        return (b'\x89PNG\r\n\x1a\n' + part(b'IHDR', struct.pack('>IIBBBBB', 8, 8, 8, 2, 0, 0, 0))
                + part(b'IDAT', zlib.compress(raw)) + part(b'IEND', b''))
    pa, pb = png((200, 30, 30)), png((30, 30, 200))
    sh('printf %s %s | base64 -d >/home/user/a.png; printf %s %s | base64 -d >/home/user/b.png; rm -f /home/user/gotpic'
       % ('%s', base64.b64encode(pa).decode(), '%s', base64.b64encode(pb).decode()))
    g = Gui('foot', 'sh', '-c', 'wl-copy --type image/png </home/user/a.png; '
            'until wl-paste --type image/png 2>/dev/null | cmp -s - /home/user/b.png; do sleep 0.2; done; echo got >/home/user/gotpic; sleep 30')
    g.until('window')
    mac = os.path.join(tmp, 'clip.png')
    for _ in range(50):
        if g.do('image ' + mac) == str(len(pa)):
            break
        time.sleep(0.2)
    with open(mac, 'rb') as f:
        check("a picture copied in Linux is on the Mac's clipboard", f.read() == pa)
    with open(mac, 'wb') as f:
        f.write(pb)
    g.do('copyimage ' + mac)
    for _ in range(50):
        if sh('cat /home/user/gotpic 2>/dev/null') == 'got':
            break
        time.sleep(0.2)
    check("a picture copied on the Mac pastes in Linux", sh('cat /home/user/gotpic 2>/dev/null') == 'got')
    g.do('close 0')
    g.end()

    # Linux's second clipboard: select, then the middle button (G.10)
    sh('rm -f /home/user/prim')
    g = Gui('foot', 'sh', '-c', 'printf "selected ✓" | wl-copy --primary; '
            'until [ "$(wl-paste --primary -n 2>/dev/null)" = "selected ✓" ]; do sleep 0.2; done; echo ok >/home/user/prim; sleep 30')
    g.until('window')
    g.do('copy on the Mac')
    for _ in range(50):
        if sh('cat /home/user/prim 2>/dev/null') == 'ok':
            break
        time.sleep(0.2)
    check("Linux's second clipboard, between its programs only", sh('cat /home/user/prim 2>/dev/null') == 'ok'
          and g.do('text') == 'on the Mac', (sh('cat /home/user/prim 2>/dev/null'), g.do('text')))
    g.do('close 0')
    g.end()

    g = Gui('foot', 'sh', '-c', 'printf "from Linux ✓" | wl-copy; sleep 30')
    g.until('window')
    a = g.until('Linux', 5, 'text')
    check("copied in Linux, on the Mac's clipboard", a == 'from Linux ✓', repr(a))

    # Either side dies
    before = sh('ls -d /tmp/linoxs-gui.* | wc -l')
    subprocess.run(['pkill', '-P', str(g.p.pid)])
    check('the window program dies: the Linux program ends', g.end() is not None and
          g.p.returncode != 'still running', g.p.returncode)
    left, ms = leftovers()
    check('and nothing is left (there was %s), after %d ms' % (before, ms), not left, left)

    g = Gui('thunar', '/home/user/demo')
    g.until('demo')
    kid = subprocess.run(['pgrep', '-P', str(g.p.pid)], capture_output=True, text=True).stdout.split()
    g.p.kill()
    g.p.wait()
    end = time.time() + 5
    while time.time() < end and any(subprocess.run(['ps', '-p', k], capture_output=True).returncode == 0 for k in kid):
        time.sleep(0.05)
    check('linoxs is killed: its window goes', time.time() < end)
    left, ms = leftovers()
    check('and its Linux program, after %d ms' % ms, not left, left)

    g = Gui('no-such-program')
    check('a program that is not there: 127', g.end() == 127, g.p.returncode)

    g = Gui('wayland-info')
    check('a program without windows gives its status', g.end() == 0, g.p.returncode)

    # Memory: what programs shared is let go
    def shm():
        return int(sh("awk '/^Shmem:/ { print $2 }' /proc/meminfo"))
    a = shm()
    for _ in range(5):
        g = Gui('thunar', '/home/user/demo')
        g.until('demo')
        g.do('close 0')
        g.end()
    b = shm()
    check('five more windows later, shared memory is the same (%d, %d KB)' % (a, b), b - a < 3000)

    linoxs('env', 'stop', NAME)
    print('%d failed' % failed)
    return failed != 0


sys.exit(main())

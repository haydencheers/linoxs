#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""desktop-test.py: whole desktops in one window (`linoxs desktop`).

For each of Xfce, Plasma and GNOME an environment `desk-KIND`, made once with
`linoxs desktop new` (minutes, and 1.5 to 3 GB each) and kept, is opened with
windows hidden: its window comes at the size asked for, and draws a desktop
(a picture of more than a few colours). In each, a terminal is found and
started from the desktop's own search, with the keyboard, and a command typed
in it runs. The window and its app have the desktop's name; text copied on
the Mac is in the desktop's own clipboard, and the other way. GNOME's screen
follows its window's size. A variable given with `linoxs desktop -e` is in
the terminal's environment. Logging out of the desktop ends it, and closes the
window. It draws on the Mac's GPU, and what it starts is told to as well; with
LINOXS_OPENGL=cpu it draws with the processor. Run from the repository; LINOXS_HOME
is the store. Needs Docker Hub and Debian's mirrors the first time."""
import os, re, subprocess, sys, tempfile, time, zlib, struct

X = os.getcwd() + '/build/host/linoxs'
tmp = tempfile.mkdtemp(prefix='linoxs-desktop-')
bad = 0
KEYS = dict(zip('asdfhgzxcv', range(10)))
KEYS.update({'b': 11, 'q': 12, 'w': 13, 'e': 14, 'r': 15, 'y': 16, 't': 17, 'o': 31, 'u': 32, 'i': 34, 'p': 35,
             'l': 37, 'j': 38, 'k': 40, 'n': 45, 'm': 46, ' ': 49, '/': 44, '.': 47, '>': None, '\n': 36})


def check(what, ok, got=''):
    global bad
    print(('PASS  ' if ok else 'FAIL  ') + what + ('' if ok else f': {got}'), flush=True)
    bad += not ok


def run(*a, timeout=1800):
    return subprocess.run([X, *a], capture_output=True, text=True, timeout=timeout, stdin=subprocess.DEVNULL)


def colours(path):
    """How many colours a PNG of ours has, roughly (every 7th pixel of every 7th row)."""
    d = open(path, 'rb').read()
    w, h = struct.unpack('>II', d[16:24])
    idat, i = b'', 8
    while i < len(d):
        n, k = struct.unpack('>I4s', d[i:i + 8])
        if k == b'IDAT':
            idat += d[i + 8:i + 8 + n]
        i += 12 + n
    raw, bpp = zlib.decompress(idat), 4 if d[25] == 6 else 3
    stride, seen, prev = w * bpp + 1, set(), bytearray(w * bpp)
    for y in range(h):		# undo the filters, as PNG says
        f, row = raw[y * stride], bytearray(raw[y * stride + 1:(y + 1) * stride])
        for x in range(len(row)):
            a = row[x - bpp] if x >= bpp else 0
            b, c = prev[x], prev[x - bpp] if x >= bpp else 0
            if f == 1: row[x] = (row[x] + a) & 255
            elif f == 2: row[x] = (row[x] + b) & 255
            elif f == 3: row[x] = (row[x] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[x] = (row[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        if y % 7 == 0:
            seen.update(bytes(row[x:x + 3]) for x in range(0, len(row), 7 * bpp))
        prev = row
    return len(seen)


class Desk:
    def __init__(self, name, size, *more):
        fifo = f'{tmp}/{name}{len(more)}'
        os.mkfifo(fifo)
        self.err = open(fifo + '.err', 'w+')
        # -e after the name, as a variable for the desktop's programs
        self.p = subprocess.Popen([X, 'desktop', name, size, '-e', 'LINOXS_DESK_TEST=given-' + name, *more], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                  stderr=self.err, text=True, env=dict(os.environ, LINOXS_WINDOW_TEST=fifo, LINOXS_WINDOW_SCALE='2'))
        self.f = open(fifo, 'w')

    def do(self, c):
        try:
            self.f.write(c + '\n')
            self.f.flush()
        except BrokenPipeError:
            return 'gone'
        return self.p.stdout.readline().strip()

    def until(self, pattern, seconds=40):
        end = time.time() + seconds
        while True:
            a = self.do('windows')
            if re.search(pattern, a) or time.time() > end or self.p.poll() is not None:
                return a
            time.sleep(0.1)

    def keys(self, text):
        for ch in text:
            self.do('key %d' % KEYS[ch])

    def end(self):
        try:
            return self.p.wait(20)
        except subprocess.TimeoutExpired:
            self.p.terminate()
            return 'still running'


def driver(kind, name):
    """Which of Mesa's Vulkan drivers the desktop's compositor has loaded, if any"""
    c = {'xfce': 'labwc', 'plasma': 'kwin_wayland', 'gnome': 'gnome-shell'}[kind]
    return run('env', 'exec', '-u', 'root', name, 'sh', '-c', f'grep -o "libvulkan_[a-z]*" /proc/$(pgrep -o -x {c})/maps | sort -u').stdout.split()


# KIND: how its terminal is started. Xfce: the terminal in its dock, as its
# shortcuts are X11's, which labwc does not have. Plasma: KRunner (Alt-Space).
# GNOME: the overview, open at the start, takes typing.
HOW = {'xfce': None, 'plasma': ('key 49 alt', 'konsole'), 'gnome': (None, 'term')}

kinds = [k for k in sys.argv[1:] if k in HOW] or list(HOW)
names = run('ls').stdout.split()
for kind in kinds:
    name = 'desk-' + kind
    if name not in names:
        r = run('desktop', 'new', name, kind)
        check(f'{kind}: made with linoxs desktop new', r.returncode == 0, r.stderr[-800:])
    run('env', 'exec', '-u', 'root', name, 'rm', '-f', '/tmp/desk-ok')
    d = Desk(name, '1200x780')
    a = d.until(r'window 1200x780')
    check(f'{kind}: its window, at the size asked for', 'window 1200x780' in a, a)
    time.sleep(16)
    shot = f'{tmp}/{kind}.png'
    d.do(f'shot 0 {shot}')
    n = colours(shot) if os.path.exists(shot) else 0
    check(f'{kind}: a desktop is drawn', n > 40, f'{n} colours')
    got = driver(kind, name)
    check(f'{kind}: on the GPU', 'libvulkan_virtio' in got, got)
    if kind == 'xfce':
        d.do('move 0 528 753')		# the second in its dock, once it has seen the pointer
        time.sleep(0.5)
        for c in ('move 0 529 754', 'down', 'up'):
            d.do(c)
    else:
        if HOW[kind][0]:
            d.do(HOW[kind][0])
            time.sleep(3)
        d.keys(HOW[kind][1])
        time.sleep(4)
        d.keys('\n')
    time.sleep(8)
    d.keys('touch /tmp/desk.ok\n')
    time.sleep(2)
    ok = run('env', 'exec', name, 'sh', '-c', 'ls /tmp/desk.ok 2>/dev/null; rm -f /tmp/desk.ok').stdout.strip()
    if ok != '/tmp/desk.ok':
        d.do(f'shot 0 {tmp}/{kind}-term.png')
    check(f'{kind}: a terminal started from the desktop, and a command typed in it', ok == '/tmp/desk.ok',
          f'nothing ran; see {tmp}/{kind}-term.png')
    # linoxs desktop -e: also in a terminal the desktop started (GNOME's through D-Bus)
    term = {'xfce': 'xfce4-terminal', 'plasma': 'konsole', 'gnome': 'gnome-terminal-server'}[kind]
    got = run('env', 'exec', '-u', 'root', name, 'sh', '-c', f'for p in $(pgrep -f "(^|/){term}( |$)"); do tr "\\0" "\\n" '
              '</proc/$p/environ | sed -n "s/^LINOXS_DESK_TEST=//p"; done').stdout.split()
    check(f'{kind}: linoxs desktop -e reaches its terminal', got == ['given-' + name], got)
    got = run('env', 'exec', '-u', 'root', name, 'sh', '-c', f'for p in $(pgrep -f "(^|/){term}( |$)"); do tr "\\0" "\\n" '
              '</proc/$p/environ | sed -n "s/^MESA_LOADER_DRIVER_OVERRIDE=//p"; done').stdout.split()
    check(f'{kind}: and so what it starts', got == ['zink'], got)
    title = {'xfce': 'Xfce', 'plasma': 'KDE Plasma', 'gnome': 'GNOME'}[kind]
    a = d.do('windows')
    check(f'{kind}: the window is called "{title}: {name}"', a.endswith(f'{title}: {name}'), a)
    a = d.do('app')
    check(f'{kind}: its app is "{title} ({name})"', a.endswith(f'; {title} ({name})'), a)
    # The clipboard: as the desktop's programs see it, with their variables
    see = ('p=$(pgrep -x xfce4-panel || pgrep -x plasmashell || pgrep -x gnome-shell | head -1); p=${p%%%%[!0-9]*}; '
           'eval "$(tr "\\0" "\\n" </proc/$p/environ | grep -E "^(XDG_RUNTIME_DIR|WAYLAND_DISPLAY)=" | sed "s/^/export /")"; '
           'if [ %s = gnome ]; then export DISPLAY=:2 XAUTHORITY=$(ls -t $XDG_RUNTIME_DIR/.mutter-Xwaylandauth.* | head -1); %s; '
           'else %s; fi')
    user = 'root'		# who may reach the desktop's sockets, whoever runs it
    d.do('copy from-the-mac-' + kind)
    time.sleep(4)
    got = run('env', 'exec', '-u', user, name, 'sh', '-c', see % (kind, 'timeout 3 xclip -selection clipboard -o',
                                                          'timeout 3 wl-paste -n')).stdout.strip()
    check(f'{kind}: the Mac\'s clipboard in the desktop', got == 'from-the-mac-' + kind, got)
    run('env', 'exec', '-u', user, name, 'sh', '-c', see % (kind, 'printf from-%s | xclip -selection clipboard -i' % kind,
                                                     'printf from-%s | wl-copy' % kind))
    time.sleep(3 if kind != 'gnome' else 5)
    got = d.do('text')
    check(f'{kind}: the desktop\'s clipboard on the Mac', got == 'from-' + kind, got)
    # As the desktop's user, on its own bus, which answers nobody else
    proc = {'xfce': 'xfce4-session', 'plasma': 'plasmashell', 'gnome': 'gnome-shell'}[kind]
    owner = run('env', 'exec', name, 'sh', '-c', f'stat -c %U /proc/$(pgrep -x {proc} | head -1)').stdout.strip()
    on_bus = (f'P=$(pgrep -x {proc} | head -1); export DBUS_SESSION_BUS_ADDRESS='
              '$(tr "\\0" "\\n" </proc/$P/environ | sed -n "s/^DBUS_SESSION_BUS_ADDRESS=//p"); ')
    if kind == 'gnome':		# its screen follows the window's size (points: SCALE 1 in its X)
        d.do('size 0 800 520')
        time.sleep(4)
        mode = run('env', 'exec', '-u', owner, name, 'sh', '-c', on_bus + 'gdbus call --session --dest org.gnome.Mutter.DisplayConfig '
                   '--object-path /org/gnome/Mutter/DisplayConfig --method org.gnome.Mutter.DisplayConfig.GetCurrentState').stdout
        cur = re.findall(r"\('(\d+x\d+)@[^)]*'is-current': <true>", mode)
        check('gnome: its screen follows the window to 800x520', cur == ['800x520'], cur or mode[-300:])
    # Log out as its own menu does
    how = {'xfce': 'xfce4-session-logout --logout',
           'plasma': 'dbus-send --session --type=method_call --dest=org.kde.Shutdown /Shutdown org.kde.Shutdown.logout',
           'gnome': 'gdbus call --session --dest org.gnome.SessionManager --object-path /org/gnome/SessionManager '
                    '--method org.gnome.SessionManager.Logout 0'}[kind]
    run('env', 'exec', '-u', owner, name, 'sh', '-c', on_bus + how)
    check(f'{kind}: logging out ends it, and its window', d.end() == 0, d.p.returncode)
    d = Desk(name, '1200x780', '-e', 'LINOXS_OPENGL=cpu')
    d.until(r'window 1200x780')
    time.sleep(14)
    shot = f'{tmp}/{kind}-cpu.png'
    d.do(f'shot 0 {shot}')
    n, got = colours(shot) if os.path.exists(shot) else 0, driver(kind, name)
    check(f'{kind}: and with the processor, when asked', n > 40 and 'libvulkan_virtio' not in got, f'{n} colours, {got}')
    run('env', 'stop', name)
    d.end()
print('PASS' if not bad else 'FAIL')
sys.exit(1 if bad else 0)

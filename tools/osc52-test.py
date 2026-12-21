#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Copying from a terminal program with OSC 52 (plan G.10, cli/osc52.c).

  LINOXS_HOME=STORE tools/osc52-test.py

Through a pty, as in the Mac's Terminal; the text goes to a file
(LINOXS_OSC52_FILE), not to the Mac's clipboard. Uses a container osc52-t
(alpine:3.21), removed at the end.
"""
import base64, os, pty, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LINOXS = os.environ.get('LINOXS', ROOT + '/build/host/linoxs')
OUT = os.path.join(tempfile.mkdtemp(prefix='osc52-'), 'copied')
failed = 0


def check(what, ok, detail=''):
    global failed
    failed += not ok
    print('%-4s %s%s' % ('ok' if ok else 'FAIL', what, '' if ok else ': ' + str(detail)), flush=True)


def in_terminal(script, **env):
    """linoxs exec -it, in a pty; what reached the terminal, what was copied"""
    if os.path.exists(OUT):
        os.unlink(OUT)
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(LINOXS, [LINOXS, 'exec', '-it', 'osc52-t', 'sh', '-c', script],
                  dict(os.environ, LINOXS_OSC52_FILE=OUT, **env))
    data = b''
    while True:
        try:
            d = os.read(fd, 4096)
        except OSError:
            break
        if not d:
            break
        data += d
    os.waitpid(pid, 0)
    return data, open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else None


subprocess.run([LINOXS, 'rm', '-f', 'osc52-t'], capture_output=True)
r = subprocess.run([LINOXS, 'run', '-d', '--name', 'osc52-t', 'alpine:3.21', 'sleep', '600'], capture_output=True, text=True)
if r.returncode:
    sys.exit(r.stderr)

text = 'héllo ✓ from Linux'
b = base64.b64encode(text.encode()).decode()
# A title first; the sequence in two writes, ended by ESC \
data, got = in_terminal("printf '\\033]0;a title\\007'; printf '\\033]52;c;%s'; sleep 0.3; printf '%s\\033\\\\done\\n'" % (b[:5], b[5:]))
check('a program that copies with OSC 52 puts the text on the clipboard', got == text, repr(got))
check('and the terminal still gets it', b'\033]52;' in data and b'done' in data, data[-80:])
data, got = in_terminal("printf '\\033]52;c;%s\\007'" % base64.b64encode(b'second').decode())
check('ended by BEL', got == 'second', repr(got))
data, got = in_terminal("printf '\\033]52;c;%s\\007'" % b, LINOXS_OSC52='0')
check('LINOXS_OSC52=0: not', got is None, repr(got))
data, got = in_terminal("printf '\\033]52;c;?\\007'")
check('a question for the clipboard is not answered', got is None and b'52;c;' not in data.split(b'?')[-1], repr(got))
subprocess.run([LINOXS, 'rm', '-f', 'osc52-t'], capture_output=True)
print('%d failed' % failed)
sys.exit(failed != 0)

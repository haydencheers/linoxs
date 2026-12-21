#!/usr/bin/env python3
"""sound-test.py: sound from Linux reaches the Mac unchanged (decision 0018).

An environment `sound-test` (made once, from debian:13, with PipeWire; kept) is
started with LINOXS_SOUND, so that its keeper writes what it would play to a
file. A tone of 440 Hz at half volume, 2 s, played with PulseAudio's paplay,
must arrive whole: as long, as high, as loud, and without a sample lost or out
of place. Also: process 1 writes PipeWire's setting again when it has gone.
Run from the repository; LINOXS_HOME is the store."""
import math, os, struct, subprocess, sys, tempfile

X = os.getcwd() + '/build/host/linoxs'
E = 'sound-test'
bad = 0


def check(what, ok, got=''):
    global bad
    print(('PASS  ' if ok else 'FAIL  ') + what + ('' if ok else f': {got}'), flush=True)
    bad += not ok


def run(*a, script=None, env=None, timeout=300):
    return subprocess.run([X, *a], input=script, capture_output=True, text=True, timeout=timeout,
                          env={**os.environ, **(env or {})})


PLAY = r'''
export XDG_RUNTIME_DIR=/run/sound-test; mkdir -p $XDG_RUNTIME_DIR; chmod 700 $XDG_RUNTIME_DIR
pipewire >/dev/null 2>&1 & a=$!; sleep 0.5
wireplumber >/dev/null 2>&1 & b=$!; pipewire-pulse >/dev/null 2>&1 & c=$!
until pactl info >/dev/null 2>&1; do sleep 0.1; done; sleep 1
pactl info | grep 'Default Sink'
sox -n -r 48000 -c 2 -b 16 /tmp/tone.wav synth 2 sine 440 vol 0.5
t=$(date +%s%N); paplay /tmp/tone.wav; echo "paplay $? $(( ($(date +%s%N) - t) / 1000000 ))"
sleep 0.3; kill $a $b $c
'''

if E not in run("ls").stdout.split():
    r = run('create', E, '--image', 'debian:13')
    check('the environment is made', r.returncode == 0, r.stderr)
    r = run('run', E, 'sh', '-c', 'apt-get update -qq && apt-get install -y -qq --no-install-recommends '
            'pipewire pipewire-pulse wireplumber pulseaudio-utils sox >/dev/null', timeout=900)
    check('PipeWire is installed', r.returncode == 0, r.stderr[-500:])

out = tempfile.mkdtemp() + '/sound.raw'
open(out, 'w').close()
run('stop', E)
r = run('start', E, env={'LINOXS_SOUND': out})
check('it starts with the keeper in test mode', r.returncode == 0, r.stderr)

r = run('run', E, 'sh', '-c', 'rm -f /etc/pipewire/pipewire.conf.d/50-linoxs.conf')
r = run('run', E, 'cat', '/etc/pipewire/pipewire.conf.d/50-linoxs.conf')
check("PipeWire's setting is there again", 'pipe-tunnel' in r.stdout and '/dev/linoxs/sound-out' in r.stdout, r.stdout + r.stderr)

r = run('run', E, 'sh', '-s', script=PLAY, timeout=120)
check('our sink is the one programs play to', 'Default Sink: linoxs-mac' in r.stdout, r.stdout + r.stderr)
p = [l.split() for l in r.stdout.splitlines() if l.startswith('paplay ')]
check('paplay ends well, in about the time of the tone', p and p[0][1] == '0' and 1900 <= int(p[0][2]) <= 2600, r.stdout)

d = open(out, 'rb').read()
n = len(d) // 8
L = struct.unpack('<%df' % (2 * n), d[:8 * n])[0::2] if n else []
nz = [i for i, v in enumerate(L) if abs(v) > 1e-6]
if not nz:
    check('the tone arrives', False, f'{len(d)} bytes, all silent')
else:
    a, b = nz[0], nz[-1]
    secs = (b - a + 1) / 48000
    cycles = sum(1 for i in range(a + 1, b + 1) if L[i - 1] < 0 <= L[i])
    step = max(abs(L[i] - L[i - 1]) for i in range(a + 1, b + 1))
    clean = 0.5 * 2 * math.sin(math.pi * 440 / 48000)
    peak = max(L)
    check('the tone arrives whole: 2 s', abs(secs - 2) < 0.005, f'{secs:.4f} s')
    check('at 440 Hz', abs(cycles / secs - 440) < 1, f'{cycles / secs:.1f} Hz')
    check('at half volume', abs(peak - 0.5) < 0.005, f'{peak:.4f}')
    check('without a sample lost or out of place', step <= clean * 1.01, f'largest step {step:.4f}, {clean:.4f} for a clean sine')
run('stop', E)
sys.exit(1 if bad else 0)

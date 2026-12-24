#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""sound-test.py: sound from Linux reaches the Mac unchanged (decision 0018).

Two environments, `sound-test` and `sound-test-systemd` (--init systemd), made
once from debian:13 with PipeWire and a user `ordinary`, and kept, are each
started with LINOXS_SOUND, so that its keeper writes what it would play to a
file. A tone of 440 Hz at half volume, 2 s, played with PulseAudio's paplay,
must arrive whole: as long, as high, as loud, and without a sample lost or out
of place; played by root and by `ordinary`. And backwards, with LINOXS_MIC: a
tone of 330 Hz in a file stands in for the Mac's microphone, and must arrive
whole in what `parec` records from the default source; afterwards the
microphone is off again (process 1 has filled its pipe with silence). Without systemd linoxs starts
PipeWire for all; with it, for root only, and the user's own systemd starts the
user's. Also: process 1 writes PipeWire's setting again when it has gone. With
systemd, root's and the user's PipeWire play at the same moment (440 and 660
Hz), and each arrives whole as a stream of its own, which the keeper mixes.
Run from the repository; LINOXS_HOME is the store."""
import math, os, struct, subprocess, sys, tempfile, time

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
sox -n -r 48000 -c 2 -b 16 /tmp/tone.wav synth 2 sine 440 vol 0.5; chmod 644 /tmp/tone.wav
echo "sink: $(pactl get-default-sink 2>&1)"
t=$(date +%s%N); paplay /tmp/tone.wav; echo "paplay $? $(( ($(date +%s%N) - t) / 1000000 ))"
'''

def tone(who, d, hz=440, vol=0.5):
    n = len(d) // 8
    L = struct.unpack('<%df' % (2 * n), d[:8 * n])[0::2] if n else []
    # What is recorded comes through PipeWire's resampler, which ripples
    # faintly before a tone and settles within half a percent of its pitch
    mic = hz == 330
    nz = [i for i, v in enumerate(L) if abs(v) > (0.002 if mic else 1e-6)]
    if not nz:
        return check(f'{who}: the tone arrives', False, f'{len(d)} bytes, all silent')
    a, b = nz[0], nz[-1]
    secs = (b - a + 1) / 48000
    cycles = sum(1 for i in range(a + 1, b + 1) if L[i - 1] < 0 <= L[i])
    step = max(abs(L[i] - L[i - 1]) for i in range(a + 1, b + 1))
    clean = vol * 2 * math.sin(math.pi * hz / 48000)
    peak = max(L)
    check(f'{who}: the tone arrives whole, 2 s', abs(secs - 2) < (0.01 if mic else 0.005), f'{secs:.4f} s')
    check(f'{who}: at {hz} Hz', abs(cycles / secs - hz) < (2 if mic else 1), f'{cycles / secs:.1f} Hz')
    check(f'{who}: at volume {vol}', abs(peak - vol) < 0.005, f'{peak:.4f}')
    # PipeWire's pipe source adjusts its rate a little: up to 15% more
    check(f'{who}: without a sample lost or out of place', step <= clean * (1.01 if hz == 440 else 1.15),
          f'largest step {step:.4f}, {clean:.4f} for a clean sine')


for E, init in ('sound-test', []), ('sound-test-systemd', ['--init', 'systemd']):
    if E not in run("ls").stdout.split():
        r = run('env', 'new', E, '--image', 'debian:13', *init)
        check(f'{E}: the environment is made', r.returncode == 0, r.stderr)
        r = run('env', 'run', E, 'sh', '-c', 'apt-get update -qq && apt-get install -y -qq --no-install-recommends '
                'pipewire pipewire-pulse wireplumber pulseaudio-utils sox >/dev/null', timeout=900)
        check(f'{E}: PipeWire is installed', r.returncode == 0, r.stderr[-500:])

    run('env', 'run', E, 'sh', '-c', 'id ordinary >/dev/null 2>&1 || useradd -m -u 1000 ordinary')
    # Taken away before the start, not after: PipeWire starts with the first
    # session and must find it then
    run('env', 'run', E, 'sh', '-c', 'rm -f /etc/pipewire/pipewire.conf.d/50-linoxs.conf')
    out = tempfile.mkdtemp() + '/sound.raw'
    open(out, 'w').close()
    mic = out + '.mic'
    with open(mic, 'wb') as f:
        # silence first, as a microphone takes to begin: the first 42 ms of
        # what comes are let go (decision 0018)
        f.write(bytes(8 * 9600))
        f.write(b''.join(struct.pack('<ff', v, v) for v in (0.4 * math.sin(2 * math.pi * 330 * i / 48000) for i in range(96000))))
    run('env', 'stop', E)
    r = run('env', 'start', E, env={'LINOXS_SOUND': out, 'LINOXS_MIC': mic})
    check(f'{E}: it starts with the keeper in test mode', r.returncode == 0, r.stderr)

    r = run('env', 'run', E, 'cat', '/etc/pipewire/pipewire.conf.d/50-linoxs.conf')
    check(f"{E}: PipeWire's setting is there again", 'pipe-tunnel' in r.stdout and 'linoxs-sound-out' in r.stdout, r.stdout + r.stderr)

    for who, user in ('root', []), ('ordinary', ['--user', 'ordinary']):
        who = f'{E}, {who}'
        before = os.path.getsize(out)
        r = run('env', 'run', *user, E, 'sh', '-s', script=PLAY, timeout=120)
        p = [l.split() for l in r.stdout.splitlines() if l.startswith('paplay ')]
        check(f'{who}: paplay ends well, in about the time of the tone', p and p[0][1] == '0' and 1900 <= int(p[0][2]) <= 2600, r.stdout + r.stderr)
        time.sleep(0.5)
        tone(who, open(out, 'rb').read()[before:])

        r = subprocess.run([X, 'env', 'run', *user, E, 'sh', '-c', 'parec --format=float32le --rate=48000 --channels=2 2>/dev/null | head -c 1152000'],
                           capture_output=True, timeout=60)
        check(f'{who}: 3 s recorded', len(r.stdout) == 1152000, f'{len(r.stdout)} bytes; {r.stderr[-300:]}')
        tone(who + ', recorded', r.stdout, 330, 0.4)
        time.sleep(2)
        r = run('env', 'run', E, 'perl', '-e', 'open(F, "<", "/dev/linoxs/sound-in") or die; $b = pack("L", 0); '
                'ioctl(F, 0x541B, $b); print unpack("L", $b)')
        check(f'{who}: the microphone is off again', r.stdout.strip().isdigit() and int(r.stdout) >= 16384, r.stdout + r.stderr)
    if init:	# two PipeWires at once: root's and ordinary's own
        streams = lambda: {f: os.path.getsize(f) for f in (out + '.%d' % i for i in range(8)) if os.path.exists(f)}
        was = streams()
        both = r"""sox -n -r 48000 -c 2 -b 16 /tmp/t$1.wav synth 2 sine $1 vol 0.5; paplay /tmp/t$1.wav; echo "paplay $?" """
        ps = [subprocess.Popen([X, 'env', 'run', *u, E, 'sh', '-c', both, '-', hz], stdout=subprocess.PIPE, text=True)
              for u, hz in (([], '440'), (['--user', 'ordinary'], '660'))]
        outs = [p.communicate(timeout=120)[0] for p in ps]
        check(f'{E}: both play at once', all('paplay 0' in o for o in outs), outs)
        time.sleep(0.5)
        got = {f: open(f, 'rb').read()[was.get(f, 0):] for f in streams()}
        got = {f: d for f, d in got.items() if len(d) > 48000}
        check(f'{E}: two streams, one for each PipeWire', len(got) == 2, {f: len(d) for f, d in got.items()})
        for (f, d) in sorted(got.items(), key=lambda x: x[0]):
            L = struct.unpack('<%df' % (len(d) // 4), d[:len(d) // 4 * 4])[0::2]
            nz = [i for i, v in enumerate(L) if abs(v) > 1e-6]
            cycles = sum(1 for i in range(nz[0] + 1, nz[-1] + 1) if L[i - 1] < 0 <= L[i]) if nz else 0
            hz = 440 if abs(cycles / 2 - 440) < abs(cycles / 2 - 660) else 660
            tone(f'{E}, both at once, the {hz} Hz stream', d, hz)
    run('env', 'stop', E)
sys.exit(1 if bad else 0)

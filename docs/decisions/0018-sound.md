# 0018: Sound

Status: playing is built, 21 Dec 2026 (plan G.9): `guest/init/sessions.c`
(`make_sound`, `read_sound`), `cli/sound.c`, test `tools/env/sound-test.py`.
Heard on the real speakers by the owner, 21 Dec 2026. PipeWire starts by itself.
Recording finished 25 Dec 2026, see below; the Mac's real microphone has not
been tried. Claims marked [I] are from memory and not yet checked.

## The question

Linux programs in an environment should play and record sound through the
Mac's own sound, as its own programs do: the output chosen on the Mac
(speakers, headphones, AirPods), its volume, and the microphone only after
macOS has asked the user. Programs with windows and without (`linoxs run ENV
mpv song.mp3`) alike.

## How Linux programs make sound

Almost all speak to a sound server: PulseAudio's protocol, today usually
answered by PipeWire (`pipewire-pulse`); some speak to PipeWire directly, a few
only to ALSA, which then goes to the server through ALSA's `pulse` plug-in. So
one server in the environment covers all three. There is no sound hardware in
the machine and none is needed.

## Proposal

1. **In the environment: PipeWire**, with `pipewire-pulse` and WirePlumber,
   from the distribution's packages, started by the session as now the D-Bus
   session is (or by systemd's user units with `--init systemd`).
2. **One sink and one source that are pipes.** PipeWire's `pipe-tunnel` module
   writes what is played to a named pipe as plain samples (48 kHz, 2
   channels, 32-bit float) and reads what is recorded from another.
   `/dev/linoxs/sound-out` and `/dev/linoxs/sound-in`, made by process 1 like
   `/dev/linoxs/links`.
3. **Across:** process 1 reads the pipe and sends the samples to the
   environment's keeper on the Mac as frames of a new kind (`S_SOUND`), on the
   same connection as links. The keeper is there whenever the environment runs,
   with windows or without, so sound needs no window.
4. **On the Mac:** the keeper plays them with Core Audio (`AudioQueue` in
   AudioToolbox, a C interface, so it fits `cli/env.c`), on the output macOS has
   chosen; it follows a change of output by itself [I]. Recording starts only
   when a Linux program opens the source; that is when macOS asks for the
   microphone, once, for `linoxs`.
5. **Timing:** a queue of about 40 ms on the Mac. PipeWire is told this
   latency, so that video players keep sound and picture together.

## Not chosen

- **A PulseAudio server of our own** (the protocol answered in process 1, or on
  the Mac): a large protocol to write, and PipeWire's own clients would not use
  it.
- **A sound device in the kernel** (virtio-snd or a UML driver): ALSA programs
  would work without a server, but every program that wants PulseAudio would
  still need one, and the kernel change is larger.
- **PulseAudio over TCP to a server on the Mac:** needs PulseAudio installed on
  the Mac.

## Tried: the Linux half

21 Dec 2026, `tools/env/sound-trial.sh` in `linoxs run --rm debian:13`
(PipeWire 1.4.2, WirePlumber, `pipewire-pulse`, all from Debian; no systemd,
no D-Bus): with only the configuration above, PulseAudio's `pactl` sees
"PulseAudio (on PipeWire 1.4.2)" with our pipe as its default sink. `paplay`
of a 2 s tone of 440 Hz at half volume took 2.1 s, and what came out of the
pipe was that tone: 439 Hz counted, peak 0.500, 32-bit float, two channels.
So nothing in the kernel or in process 1 is needed for this half.

## Built: playing

- Process 1 makes `/dev/linoxs/sound-out` when it starts, and writes
  `/etc/pipewire/pipewire.conf.d/50-linoxs.conf` in the environment at each
  session once `/usr/bin/pipewire` is there (so also after `apt-get install`
  in a running environment), unless it is there already. It reads the pipe and
  sends `S_SOUND` frames to the keeper.
- The keeper (`cli/sound.c`) plays them with an `AudioQueue`: four buffers of
  10 ms, a ring of at most 200 ms in front (beyond it the oldest is dropped),
  started by the first sound, paused after 2 s without.
- **Measured** (test mode, `LINOXS_SOUND`): the tone of 2 s, 440 Hz, half
  volume arrives exactly: 2.000 s, 439.5 Hz counted, peak 0.500, no step
  between samples larger than a clean sine's.
- **Heard:** the owner played the tone with `linoxs run` and heard it on the
  Mac (21 Dec 2026). Nothing about its quality was measured on the speakers.

## Built: PipeWire starts by itself

- **Without systemd** nothing would start it, so process 1 does, at the first
  session after it is installed: `pipewire`, `wireplumber`, `pipewire-pulse`,
  in `/run/linoxs-sound`, open to all users of the environment. It waits up to
  2 s for each socket, and starts again any that has ended. Each session gets
  `PULSE_SERVER` and `PIPEWIRE_RUNTIME_DIR`, unless it sets them itself.
- **With systemd** each user's own systemd starts PipeWire as the distribution
  means it to; ours is started inside systemd's namespaces, and only root's
  sessions are pointed to it, because Debian's units do not run for root
  (`ConditionUser=!root`).
- The pipe is open to all for reading and writing (0666): PipeWire opens it
  both ways, and with 0622 a user's own PipeWire could not start.
- **Several PipeWires** (22 Dec 2026). Under systemd root's and each user's
  PipeWire play at once; into one pipe their sound was spoilt. Now each has
  a pipe of its own: the setting names it without a folder
  (`linoxs-sound-out`), and each PipeWire runs in its own folder, ours in
  `/run/linoxs-sound`, a user's in `/run/user/UID` (a systemd drop-in,
  `WorkingDirectory=%t`). PipeWire does not expand variables in its
  setting, so this was the way. Process 1 looks for new pipes every 2 s
  while programs run, every 100 ms in the 15 s after one starts (a user's
  PipeWire starts when a program first plays, and a pipe holds about
  170 ms), and sends each as a stream of its own (`S_SOUND`'s arg). The
  keeper keeps a ring for each and adds them together. Tested: 440 and
  660 Hz played at once by root and by a user each arrive whole, in a stream
  of their own (`sound-test.py`, 34 checks). The adding was not measured.
  A PipeWire started by hand elsewhere makes its pipe where it runs, and is
  not heard.
- **Tested** (`tools/env/sound-test.py`, three rounds, all pass): in an
  environment with and one without systemd, as root and as an ordinary user,
  the tone arrives sample for sample.

## Fixed on the way

- Without systemd `/run` is on the disk, so PipeWire's sockets of an earlier
  start remained, and process 1 took PipeWire for ready before it listened:
  the first program got "Connection refused". Old sockets are now removed
  before PipeWire starts.
- `priority.session` among the module's arguments did not reach the node; it
  goes in `stream.props`.

## Recording

Built 21 Dec 2026, parked by the owner for being 2.5% too high, finished
25 Dec 2026.

- Process 1 makes `/dev/linoxs/sound-in` and keeps it full of silence.
  PipeWire's pipe source reads it only while a program records, so room in it
  means one has begun: process 1 sends `S_MIC` 1, the keeper starts the Mac's
  microphone (`AudioQueueNewInput` in `cli/sound.c`) and sends `S_MIC_DATA`
  back, which process 1 writes to the pipe. When nothing has been taken out for
  a second, `S_MIC` 0 and the microphone goes off. Nothing wakes while nobody
  records.
- **Why it was too high.** The module takes all that is in the pipe at once
  into a buffer of its own, of which it wants 8192 frames (170 ms), and
  resamples to get there (`module-pipe-tunnel.c`, `update_rate`). With 340 ms
  of silence in the pipe it played the surplus off, 2.5% fast.
- **Now** the pipe holds one page (16 KiB, 42 ms). What was in it comes off the
  first that the Mac sends, or is made up with silence if the Mac took longer
  than that to begin, so that the module's buffer stays where it wants it.
- **Measured** with a file in place of the microphone (`LINOXS_MIC`), with and
  without systemd, as root and a user: a 2 s tone of 330 Hz arrives whole, at
  328.5 to 330 Hz (the resampler settling), with a faint ripple before it. The
  first 42 ms of what the Mac sends are let go.
- **Never tried:** the Mac's real microphone, and macOS asking for it.
- **Who can listen:** once macOS has allowed it, any program in any
  environment can record. There is no setting to turn it off.

## Timing against the picture

Measured 23 Dec 2026 (Apple M4 Pro, macOS 26.7.3, the built-in speakers'
output; `LINOXS_SOUND_STATS`, which plays at volume 0 and logs the ring
every 100 ms; a 20 s tone with `paplay` in `sound-test`):

- **Before:** the sound was about a quarter of a second late, for good. Core
  Audio's queue starts calling for sound some 0.46 s after it is started;
  meanwhile PipeWire sent 0.5 s, the ring kept its 200 ms, and as the two
  sides then run at the same pace, the ring stayed at 150 to 190 ms (mean
  169) for the rest of the tone. On top: the queue's 4 buffers of 10 ms and
  the output's own 1056 + 14 + 512 frames (latency, safety offset, buffer:
  33 ms) as Core Audio gives them.
- **Now:** what the ring never got below for a second is dropped, all but
  10 ms: the ring holds 11 to 52 ms (mean 31; PipeWire writes 43 ms at a
  time), was never empty after the first second, and dropped nothing more
  after it. So about 31 + up to 40 + 33, roughly 0.1 s from PipeWire to the
  speaker: added up from the parts, not measured end to end (that needs a
  microphone and sound in the room).
- **What PipeWire is told:** nothing. The pipe sink reports a latency of 0,
  also with `latency.internal.ns` in its properties (tried), so a video
  player cannot make up for the 0.1 s. That is within what people do not
  notice for sound behind the picture (about 0.125 s, ITU-R BT.1359 [I]),
  so it is left there.
- The first 0.5 s of a sound that starts from silence is cut short by up to
  0.5 s: the same as before, when the ring dropped it.

## Under load, and telling video players

Measured 25 Dec 2026, as above, 20 s of `paplay` with ten busy loops in an
environment of 8 CPUs, and without: the ring held 11 to 52 ms (mean 31) both
times, was never empty and dropped nothing.

`ProcessLatency` set on the sink with `pw-cli` is accepted and changes nothing:
PulseAudio programs still see a latency of 0. No video was played to measure
sound against picture.

## Questions left

- The same in Ubuntu 26.04 and Fedora 43 (both have PipeWire 1.x [I]).
- Where process 1 puts the configuration: `/etc/pipewire/pipewire.conf.d/`,
  written at start when `pipewire` is installed.
- Is PipeWire in the images that people use for desktops, or must linoxs
  install it, as it asks for `xwayland`?
- What it costs: frames of 10 ms are 3,840 bytes, 384 KB/s, which is little for
  the connection.

## Tests

A tone played in the machine and compared with what Core Audio got (in test
mode the keeper writes the samples to a file instead of playing them); the
same backwards for recording, from a file; sound and timing under load (all
cores busy); an environment stopped while playing.

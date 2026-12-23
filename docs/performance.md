# Performance: linoxs, Apple container and Carrick

19 December 2026. Suite: `bench/perf/` (plan P.1, P.2). Full tables:
`results/perf/2026-12-19/report.md`; raw data: `runs.jsonl` beside it.

## In short

- **Computing runs at full speed.** Maths in C, Python, NumPy and Java takes
  the same time everywhere, within 3%. Compiling C takes the same time as in
  Apple container with one CPU.
- **Work that talks to the kernel a lot is slower**, typically 2 to 5 times
  (web servers, Redis, loopback networking), because each request to the
  kernel costs linoxs about 750 ns against 71 ns.
- **Whole applications lie between:** PostgreSQL 0.65 to 0.97 of Apple
  container's speed, Node's HTTP server 0.86, Java's 0.87.
- **linoxs is faster** at starting (0.42 s against 0.61 s), at handing work
  between two threads or processes, and with many small files in a shared
  Mac directory (1.5 to 4 times).
- **linoxs had one CPU then.** It now has several, and parallel work gains
  accordingly: see "With several CPUs" below, which has the current figures.

## Method

Apple M4 Pro (8 performance and 4 efficiency cores), 24 GB, macOS 26.7.3
(25G342), mains power. linoxs `e8c9d82`, Apple container 1.8.0, Carrick
`1e600813`. One Debian 13 image, the same archive loaded into all three; 4 GB
of memory for linoxs and Apple container. One test at a time, five rounds,
each round visiting every side with the order rotated. Figures are medians;
the tables mark a spread over 10%.

Limits of these figures:
- The Mac was not bare: the desktop and its apps were open, a macOS
  background job (`mediaanalysisd`) was busy at the start, and a few source
  files were read during the first round. Load before a test was 2.2 in the
  median, 5.8 at most (partly from the test before).
- **Disk writes in linoxs's image go to memory**, as `run --image` keeps
  nothing. Apple container and Carrick write to a disk. So linoxs's large
  lead in `rootfs_write_4k_fsync` (22x) and `sqlite_300_commits` (6.5x), and
  part of its PostgreSQL write result, is not a like-for-like win.
  Environments, which have a real disk, came after and are not measured.
- Reads are of files just written or cached: they measure the way to the
  cache, not the SSD.
- Carrick has no CPU or memory limit to set; it uses the Mac's threads.

## Selected figures

| | linoxs | Apple, 1 CPU | Apple, 4 CPUs | Carrick |
|---|---:|---:|---:|---:|
| Start and end `true` | 424 ms | 605 ms | 610 ms | 45 ms |
| One system call (getppid) | 754 ns | 71 ns | 70 ns | 4,871 ns |
| clock_gettime | 786 ns | 12 ns | 12 ns | 4 ns |
| fork, exec, wait | 378 us | 162 us | 165 us | 3,031 us |
| Hand-over between threads, there and back | 5.2 us | 19.9 us | 20.2 us | 8.6 us |
| Read a cached file | 3.9 GB/s | 33.7 GB/s | 33.4 GB/s | 0.33 GB/s |
| Read small files, Mac directory | 29,850/s | 7,737/s | 7,806/s | 12,159/s |
| Loopback TCP | 14.5 Gbit/s | 69 Gbit/s | 138 Gbit/s | 9.2 Gbit/s |
| From guest to Mac through a published port | 1.8 Gbit/s | 22.6 Gbit/s | 24.7 Gbit/s | 3.9 Gbit/s |
| nginx, 1 KB page | 48,717/s | 159,083/s | 350,820/s | fails |
| nginx from the Mac | 33,686/s | 38,600/s | 52,195/s | fails |
| Apache, 1 KB page | 26,686/s | 62,592/s | 159,369/s | fails |
| Java: javac | 658 ms | 513 ms | 273 ms | fails |
| Java: garbage collection | 1,000 ms | 846 ms | 248 ms | fails |
| Java: HTTP server and client | 4,265/s | 4,902/s | 11,719/s | fails |
| Python: JSON | 78 ms | 65 ms | 65 ms | 92 ms |
| Python: HTTP server and client | 22,928/s | 13,343/s | 14,837/s | 6,312/s |
| Node: HTTP server and client | 23,269/s | 26,922/s | 42,677/s | hangs |
| Redis SET | 62,402/s | 251,572/s | 373,832/s | hangs |
| PostgreSQL, read only | 41,433/s | 64,018/s | 70,548/s | fails |
| PostgreSQL, read and write | 6,938/s | 7,126/s | 9,585/s | fails |
| make -j4, 40 C files | 7.3 s | 7.4 s | 1.8 s | hangs |
| git status, 2,000 files | 4.4 ms | 1.1 ms | 1.0 ms | not reached |

The Mac-directory figures were measured before a machine's reach was limited
to the folders it is given (22 Dec 2026, decision 0023). That check costs
0–10% on hostfs calls in its own before-and-after measurement there; the
table was not measured again.

## Why linoxs is slow where it is

1. **Every system call leaves the VM** and comes back: about 700 of the
   750 ns is macOS's own cost for that (M1). This is the design's known
   price. The way out is fewer trips, above all for reading the clock, which
   Linux normally answers without one (**done the same day, P.4, below**).
2. **Copying data between kernel and program** ran at about 3.4 GB/s where
   Apple container reaches 28, and held back file reads, loopback and large
   web responses. **Found and fixed the same day (P.3), see below;** the
   tables above are from before.
3. **Published ports** go through the userspace NAT, a packet of at most
   1,500 bytes at a time (P.5).
4. **New processes and fresh memory** cost two to three times as much. Most
   of that was the same slow copying and clearing of pages.

## After the copy fix

The kernel's `memcpy` moved one byte at a time: the arm64 port of UML does
not build Linux's own arm64 routines and fell back to the generic C ones.
They are now used (`arch/arm64/lib`). Old and new kernel, three alternating
rounds on the same Mac (`results/perf/2026-12-19-copy/`):

| | Before | After | |
|---|---:|---:|---:|
| Read a cached file (image) | 3.8 GB/s | 25.8 GB/s | 6.9x |
| Read a cached file (Mac directory) | 3.9 GB/s | 42.6 GB/s | 10.8x |
| Loopback TCP | 14.7 Gbit/s | 123 Gbit/s | 8.4x |
| First use of 256 MiB of memory | 127 ms | 50 ms | 2.5x |
| fork, exec, wait | 380 us | 147 us | 2.6x |
| nginx, 1 MB page | 1,878/s | 3,585/s | 1.9x |
| git commit, 2,000 files | 165 ms | 89 ms | 1.9x |
| PostgreSQL, load | 346 ms | 240 ms | 1.4x |
| nginx, 1 KB page | 45,740/s | 50,542/s | 1.1x |
| Redis SET | 61,728/s | 63,191/s | 1.0x |

Small requests hardly change: they are limited by the number of system
calls, not by data.

## After the clock fix

Programs now read the time without a system call, from a page the kernel
keeps up to date (Linux's own vDSO code; the kernel's clock and the CPU's
counter are the same counter). Before and after, three alternating rounds,
both with the copy fix (`results/perf/2026-12-19-clock/`):

| | Before | After | |
|---|---:|---:|---:|
| clock_gettime | 767 ns | 10 ns | 73x |
| Redis SET | 59,970/s | 90,293/s | 1.5x |
| Redis SET, pipelined | 375,000/s | 1,096,000/s | 2.9x |
| Apache, 1 KB page | 28,332/s | 39,211/s | 1.4x |
| nginx, 1 KB page | 50,446/s | 60,962/s | 1.2x |
| PostgreSQL, read only | 43,467/s | 51,696/s | 1.2x |
| PostgreSQL, read and write | 7,113/s | 8,147/s | 1.15x |
| Java: javac | 638 ms | 520 ms | 1.2x |
| Java: HTTP server and client | 4,247/s | 4,801/s | 1.1x |

What remains is the cost of the other system calls. Apple container was not
measured again in this session: against its figures above (one CPU), nginx
would be at 0.38, Apache 0.63 and Redis SET 0.36 of its speed.

## With several CPUs

Measured 19 December 2026 after M7, linoxs and Apple container with one and
with four CPUs, three rounds, medians; same Mac, image and method as above
(load before a test 3.9 in the median, 7.0 at most). Full tables:
`results/perf/2026-12-19-smp/report.md`.

| | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 1 CPU | Apple, 4 CPUs |
|---|---:|---:|---:|---:|
| make -j4, 40 C files | 6.9 s | 1.9 s | 7.3 s | 1.9 s |
| Java: javac | 548 ms | 287 ms | 535 ms | 286 ms |
| Java: garbage collection | 866 ms | 283 ms | 855 ms | 271 ms |
| Java: HTTP server and client | 4,427/s | 10,652/s | 4,608/s | 10,725/s |
| PostgreSQL, read only | 44,867/s | 137,318/s | 63,060/s | 79,263/s |
| PostgreSQL, read and write (linoxs: in memory) | 7,053/s | 19,508/s | 7,075/s | 9,369/s |
| nginx, 1 KB page | 59,191/s | 143,631/s | 160,178/s | 327,355/s |
| nginx, 1 KB page, from the Mac | 38,151/s | 79,860/s | 41,867/s | 51,937/s |
| Apache, 1 KB page | 35,854/s | 82,358/s | 64,567/s | 158,751/s |
| Node: HTTP server and client | 24,991/s | 35,680/s | 27,010/s | 42,160/s |
| Redis SET | 91,533/s | 125,392/s | 253,165/s | 366,972/s |
| Loopback TCP | 152 Gbit/s | 268 Gbit/s | 67.9 Gbit/s | 133 Gbit/s |
| Hand-over between threads, there and back | 5.3 us | 3.9 us | 20.2 us | 20.2 us |
| One system call (getppid) | 773 ns | 796 ns | 74 ns | 73 ns |
| From guest to Mac through a published port | 2.1 Gbit/s | 2.0 Gbit/s | 24.3 Gbit/s | 25.3 Gbit/s |

So: building, Java and databases are level or ahead; servers that make many
small system calls (nginx, Apache, Redis) reach 0.3 to 0.6 of Apple
container's speed whatever the number of CPUs, because each call still costs
ten times as much. Published ports carry a tenth of the data (P.5).

**What several CPUs cost with one CPU.** The kernel before M7 against this
one with `--cpus 1`, three alternating rounds (`old-new.txt` in the same
directory). Level: system calls, hand-overs, Redis, nginx, builds. Slower:
PostgreSQL queries 13%, 64 KiB reads 22%, map and unmap 21%, fork and exec
6%, `clock_gettime` 11.3 to 12.7 ns. The PostgreSQL loss comes from giving
the scheduler an exact clock (tested: 51,389/s without it, 45,388/s with
it, same host). We take it that the scheduler now switches between client
and server more often; that was not measured. It was kept, since without it
CPU time is counted wrongly with several CPUs.

**Starting.** More CPUs made starting and stopping slower (297 ms with one,
397 ms with eight; 15 runs each). With `rcupdate.rcu_expedited=1`, which the
CLI now passes, eight take 309 ms. No other figure moved beyond its noise.
One of those 15 runs took 727 ms; not explained. The table in `report.md` is
from before this change (441 ms with four CPUs).

## After the network fix

Traffic between the Mac and the guest crosses a private socket to the
userspace NAT, so packets need not be the 1,500 bytes of an Ethernet. They
are now up to 32,752. Five rounds, the Mac otherwise idle, the same build on
all linoxs columns (`results/perf/2026-12-19-net/`); "before" is from the
table with several CPUs above:

| | Before, 4 CPUs | linoxs, 1 CPU | linoxs, 4 CPUs | Apple, 4 CPUs |
|---|---:|---:|---:|---:|
| Out of the guest | 2.0 Gbit/s | 8.7 | 8.5 | 24.7 |
| Into the guest | 5.7 Gbit/s | 10.8 | 17.3 | 46.1 |
| Round trip, 1 byte | 36 us | 52 us | 36 us | 76 us |
| nginx, 1 KB page | 79,860/s | 36,930/s | 78,329/s | 52,152/s |
| the same, new connection each time | 8,801/s | 7,836/s | 8,517/s | 14,634/s |

Sizes from 1,500 to 65,520 were measured. Above 32 KiB it gets no faster, and
at 65,520 traffic into the guest all but stops: slirp's TCP window is 64 KiB
and no longer holds two packets. That window is the limit now: the NAT is
busy less than half of the time and otherwise waits. Letting it watch for work
instead of sleeping gained 2 to 10% for a busy CPU, and was not kept.

(This limit no longer applies to published TCP ports: next section.)

Also fixed: with 64 connections at once the socket overflowed and dropped
packets, which made transfers stall (0.6 Gbit/s) or fail. Both ends now wait
for each other: 12.7 Gbit/s, none lost.

## Published ports without the NAT

A published TCP port is now a listening socket that the VM process itself
holds. For each connection the guest kernel connects to the program and
passes the data between the two sockets (`os-linoxs/hostport.c`). The NAT, a
second process with a second TCP stack, is no longer in between. Five rounds,
the Mac otherwise idle (`results/perf/2026-12-19-ports/`); "NAT" is the
section above, measured earlier the same day:

| | NAT, 1 CPU | Now, 1 CPU | Apple, 1 CPU | NAT, 4 CPUs | Now, 4 CPUs | Apple, 4 CPUs |
|---|---:|---:|---:|---:|---:|---:|
| Out of the guest, Gbit/s | 8.7 | 62.6 | 23.1 | 8.5 | 62.6 | 25.0 |
| Into the guest, Gbit/s | 10.8 | 65.2 | 51.7 | 17.3 | 78.7 | 46.7 |
| Round trip, 1 byte, us | 51.6 | 39.9 | 72.4 | 36.0 | 38.8 | 74.7 |
| New connection, us | 146 | 129 | 238 | 147 | 114 | 248 |
| nginx, 1 KB page, /s | 36,930 | 28,742 | 41,906 | 78,329 | 78,218 | 50,348 |
| the same, new connection each time, /s | 7,836 | 12,405 | 15,041 | 8,517 | 21,123 | 14,621 |

**What got worse:** many small requests to a guest with one CPU, by 22%. In a
profile of that case a third of the time is in macOS's `read` of the
connection's socket, which by itself takes 1 us. The likely reason, not
proven: `read` waits while macOS, holding the same socket, is still waking us
for it. The NAT process also did part of the work on a CPU of its own.

Only published TCP ports take this way. Published UDP ports and connections
that the guest makes still pass through the NAT.

## Memory given back to the Mac

Memory that programs in the guest free now goes back to macOS after about two
seconds (`os-linoxs/giveback.c`). Same Mac; `-m 4G`, 8 CPUs; what macOS counts
as the VM's memory (`footprint`); `results/memory/2026-12-19-giveback/`:

| | Before | Now |
|---|---:|---:|
| Idle | 83 MB | 83 MB |
| A program has written 2 GB | 2,155 MB | 2,155 MB |
| It has freed them | 2,155 MB | 121 MB, within 6 s |

Cost: giving 1 MB back takes the host about 30 us, and so does taking it back
when it is used again. In 25 figures (start, system calls, memory, `fork`,
builds, Java; four rounds each, old and new builds in turn) nothing changed
beyond the noise: from 8% slower to 12% faster, with a median of no change.

The guest's file cache is not free memory, but mostly a second copy of what
macOS caches too. The guest lets go of it (pages that are clean and not
mapped) when macOS reports memory pressure, and when it has been idle for 60
seconds (less than 1% of one CPU; `/sys/module/giveback/parameters/idle_seconds`,
0 for never). One run of `tools/memory/exit-test.py`, which reads the 1,179 MB
of files in `/usr`:

| | |
|---|---:|
| After reading them | 1,534 MB |
| After the signal for memory pressure | 182 MB, within 5 s |
| Reading them the first time | 2.04 s |
| again, from the guest's cache | 0.32 s |
| again, after the cache went | 1.27 s |

So a guest that sat idle is slower for a moment when it continues. The test
sends the signal by hand (`kill -USR1` on `linoxs-vm`); the Mac was not really
made to run short of memory.

macOS marks the pages as free at once and takes them when it needs some. That
it then takes these first was not tested, as it needs the Mac to run short of
memory. Note that `footprint` can count the guest's memory more than once,
because the process maps it more than once. That is its `phys_footprint` line,
which Activity Monitor shows too; the table's total counts each page once.
`linoxs ls` counts each once as well, since 23 December 2026.

## File changes on the Mac

A program in the guest that watches a shared folder (inotify) hears of changes
made on the Mac. `tools/watch/exit-test.py`, M4 Pro, macOS 26.7.3:

| | |
|---|---:|
| From the write on the Mac to the event in the guest, 40 writes | median 13 ms, longest 18 ms |
| Start watching a tree of 10,000 files in 100 directories | 0.01 s |
| 2,000 files changed and 100 made at once, until the last event | 0.1 to 0.2 s |

From the save to the tool having reloaded (`tools/watch/tools-test.py`, 10
saves each): `node --watch` 0.24 s, `deno run --watch` 0.23 s, traefik 0.49 s.
Most of that is the tool's own: they wait for more changes, then start again.

Apple's `container` 1.8.0 passed on no change at all in the one run tried.

What differs from changes made by a program in the guest:

- Changes of one file that follow closely can arrive as one event.
- A move is two events, "moved from" and "moved to", that are not linked
  (their cookies differ), as macOS does not say what belongs together.
- If macOS itself loses changes, as it does at times under heavy load, linoxs
  looks through the folder and reports what is new or changed. Programs also get
  Linux's notice that something was lost (`IN_Q_OVERFLOW`), as what was deleted
  cannot be found so. A file that the guest itself wrote just before can then be
  reported as changed.
- A program is told of changes once it watches something in the folder with
  inotify. fanotify does not start this.

`node --watch` stops noticing a file after it was replaced by a rename. It
does the same in a plain Linux folder, so this is Node's, not linoxs'.

## Volumes and environments

Files on a disk of their own: a named volume (decision 0010), and an
environment's `/`. Both are ext4 in a file of the Mac. `bench/perf/tests/disk.c`,
4 CPUs, 4 GB, median of five rounds in turn; M4 Pro, macOS 26.7.3, Apple
`container` 1.8.0 with one of its own volumes.

| | linoxs volume | linoxs environment | Apple volume |
|---|---:|---:|---:|
| Write a large file, MB/s | 3,960 | 3,950 | 3,340 |
| Read it again (from the guest's cache), MB/s | 40,600 | 40,500 | 24,100 |
| Random 4 KiB reads (cache), per second | 794,000 | 796,000 | 1,699,000 |
| 4 KiB writes with fsync, per second | 36,200 | 35,400 | 14,200 |
| Create small files, per second | 146,000 | 146,000 | 104,000 |
| Read small files, per second | 332,000 | 329,000 | 1,334,000 |
| stat, per second | 1,056,000 | 1,058,000 | 4,622,000 |
| Delete small files, per second | 382,000 | 337,000 | 739,000 |

Apple's column was measured some minutes before the other two, in the same
way. Where many system calls are made for little data, linoxs is 2 to 4 times
slower, as everywhere else. fsync reaches macOS here, not necessarily the SSD's
cells (decision 0008); what Apple's does was not looked at, so that row need not
compare like with like.

ext4 writes a checksum with each change of its metadata. The kernel computed
it in software; with the CPU's instructions for it (`lib/crc/um/crc32.h`)
creating small files went from 56,000 to 146,000 per second, deleting them from
74,000 to 382,000 (environment: 55,000 to 337,000).

### Making an environment or a named container

With a prepared disk kept for each image (decision 0008), in ms:

| | before | after |
|---|---|---|
| `create`, Debian 13 | 250 (239 to 290) | 12 (12 to 13) |
| `create`, PostgreSQL 17 | 279 (237 to 339) | 12 (12 to 14) |
| `run -d`, Debian 13 | 557 (483 to 667) | 333 (260 to 353) |
| `run -d`, PostgreSQL 17 | 610 (527 to 656) | 261 (250 to 351) |
| `run --rm --name`, Debian 13 | 536 (491 to 628) | 351 (280 to 374) |
| `run --rm`, Debian 13, for comparison | 273 (230 to 352) | 321 (230 to 340) |

Median of nine (least to most) on the M4 Pro with macOS 26.7.3, 20 Dec 2026, nothing
else running, one run before the first not counted. `run --rm` has not been changed:
its difference shows how much such figures vary from one minute to the next.

### With systemd in it

`create --init systemd` (decision 0016) against the same environment without that
option; PostgreSQL and nginx are installed in all, and Docker in Debian's:

| | `start`, ms | `stop`, ms | memory in use, MiB |
|---|---|---|---|
| Debian 13 | 338 (270 to 360) | 21 (8 to 23) | 43 (43 to 49) |
| with systemd | 2638 (2545 to 2675) | 217 (213 to 221) | 193 (188 to 196) |
| Ubuntu 24.04 | 271 (228 to 329) | 21 (7 to 23) | 43 (43 to 50) |
| with systemd | 2645 (2596 to 2678) | 214 (206 to 224) | 144 (140 to 156) |
| Fedora 43 | 268 (239 to 339) | 22 (7 to 22) | 45 (45 to 47) |
| with systemd | 871 (832 to 949) | 231 (215 to 250) | 166 (153 to 179) |

Median of seven (least to most) on the M4 Pro with macOS 26.7.3, 20 Dec 2026,
nothing else running, one run before the first not counted. `start` is until the
services run. In the trial for decision 0016, 2.2 of Debian's 2.4 s were
PostgreSQL's own start script. Memory is `MemTotal` less `MemAvailable`, with the
services.

## Drawing on the Mac's GPU

`tools/gpu/draw.c`: Vulkan without a window, 1920 x 1080, so the screen's rate
does not limit it. Milliseconds for a frame (less is better), median of five
runs of 300 frames (CPU: 30). M4 Pro, macOS 26.7.3, Mesa 26.3.2 on the Mac,
Debian 13's 25.0.7 in an environment with 8 CPUs and 2 GB, 20 Dec 2026.

| | Same program on the Mac itself | linoxs, GPU | linoxs, CPU (llvmpipe) |
|---|---:|---:|---:|
| A fractal (work for each pixel) | 0.460 | 0.473 | 15.95 |
| A million triangles in one call | 1.306 | 1.412 | 63.0 |
| 10,000 calls of 3 vertices | 4.638 | 6.00 | 36.3 (22.8 to 39.8) |
| 64 x 64 that the CPU reads each time | 0.156 | 0.246 | 0.126 |

The Mac's own column was measured earlier the same day than the others, also as a
median of five. Commands cost something on their way to the Mac, so many small
ones gain less (6 times the CPU's speed) than heavy ones (34 and 45 times). For
a tiny picture that is read back at once the CPU is faster.

OpenGL, with `glmark2-es2-wayland` 2023.01, off screen at 1920 x 1080, frames a
second, median of three runs of 2 s for each scene, same machine and day:

| Scene | GPU (`LINOXS_OPENGL=gpu`) | CPU (llvmpipe) |
|---|---:|---:|
| build | 3,294 | 848 |
| shading (phong) | 3,230 | 388 |
| terrain | 487 (336 to 497) | 9 |
| desktop (blur) | 3,273 | 92 |

GTK 4.18's `gtk4-widget-factory` (a 3332 x 1762 window, 60 frames a second),
run for 6 s, three times: 0.39 to 0.51 s of CPU time in Linux with Vulkan, 1.10
to 1.17 s with cairo. linoxs-gpu's own CPU time on the Mac is not in that. Its
window opens in 457 ms with Vulkan and 303 ms with cairo (median of five).

Showing such a window's picture cost 0.81 ms of copying a frame, and now none.
The sandbox of linoxs-gpu made no measurable difference (15 runs each, in turn).

**The tables above are from before the virtio-gpu** (decision 0025), when programs
reached linoxs-gpu over a socket of Mesa's for tests. The two ways compared, same
machine, median (least to most). The frames: five runs of 300, the socket's on
20 Dec 2026 (the table above), the virtio-gpu's on 23 Dec 2026. The other two
rows: both ways in turn on 23 Dec 2026.

| | Socket (`ba1e07e`) | virtio-gpu |
|---|---:|---:|
| Fractal, ms a frame | 0.473 | 0.471 (0.465 to 0.508) |
| Triangles, ms a frame | 1.412 | 1.377 (1.367 to 1.392) |
| 10,000 calls, ms a frame | 6.00 | 5.549 (5.440 to 5.585) |
| 64 x 64, read each time, ms a frame | 0.246 | 0.244 (0.240 to 0.249) |
| A whole small Vulkan program, ms (25 runs, one straight after another) | 27 (25 to 28) | 92 (34 to 103) |
| `run --rm alpine:3.21 true`, ms (15 runs) | 273 (233 to 344) | 283 (233 to 348) |

Starting a machine costs the same within the spread.
**Starting a Vulkan program became slower**:
each has a renderer of its own now. One is kept ready, with which it takes about
33 ms; the 92 are for programs that follow each other faster than the next is
ready. The kernel file grew from 138.8 to 148.7 MB, with debug information.

### Chromium

Chromium 156 (Debian 13) in `linoxs gui`, a window of 1100 x 900,
`tools/gpu/browser-test.sh`: median of three runs (least to most), 23 Dec 2026,
same machine.

| | Frames a second | CPU on the Mac, % of one core |
|---|---:|---:|
| A page scrolls, GPU | 58.4 (58.1 to 59.8) | 32 (24 to 32) |
| A page scrolls, CPU | 59.4 (59.4 to 59.5) | 64 (64 to 84) |
| A WebGL scene, GPU | 59.7 (59.3 to 59.8) | 34 (28 to 41) |
| A WebGL scene, CPU (SwiftShader) | 28.1 (17.9 to 30.8) | 640 (500 to 677) |

The screen's 60 a second are the most there can be. The CPU's share is that of
linoxs-vm, linoxs-gpu and linoxs-window; what macOS itself does to show windows is
not in it. Without a GPU Chromium has no WebGL unless told to use SwiftShader, as
here. **For plain scrolling the gain is CPU time, not smoothness.**

### Firefox

Firefox 153.9 ESR (Debian 13), the same pages, day and machine, both windows
1100 x 900: median of three runs (least to most).

| | Frames a second | CPU on the Mac, % of one core |
|---|---:|---:|
| A page scrolls, GPU | 59.5 (59.3 to 59.6) | 65 (65 to 74) |
| A page scrolls, CPU | 59.7 (59.6 to 59.7) | 102 (102 to 104) |
| A WebGL scene, GPU | 60.0 (60.0 to 60.0) | 38 (36 to 38) |
| A WebGL scene, CPU (llvmpipe) | 40.3 (40.0 to 40.3) | 743 (734 to 747) |

### Desktops

Firefox with the same pages in `linoxs desktop`, 1280 x 800; the same day and
machine, **one run each**, one after another. CPU as above, in % of one core.
Memory: what Linux uses, and what linoxs-gpu does beside it, with nothing open.

| | Scroll, frames a second | CPU | WebGL, frames a second | CPU | Idle, CPU | Memory, MB |
|---|---:|---:|---:|---:|---:|---:|
| Xfce, GPU | 59.5 | 54 | 60.0 | 54 | 0.8 | 322 + 104 |
| Xfce, CPU | 59.7 | 63 | 43.5 | 771 | 1.0 | 225 + 6 |
| Plasma, GPU | 59.5 | 63 | 60.0 | 52 | 1.0 | 421 + 446 |
| Plasma, CPU | 46.0 | 47 | 41.6 | 738 | 1.3 | 494 + 6 |
| GNOME, GPU | 60.0 | 72 | 60.0 | 52 | 6.5 | 501 + 906 |
| GNOME, CPU | 60.0 | 246 | 35.1 | 744 | 15.0 | 573 + 6 |

**The price is memory**: Xfce takes about 195 MB more, Plasma 370, GNOME 830.

## Carrick

At this commit Carrick completed start-up, the micro tests, the Mac
directory, networking, most of Python and part of Node. nginx, Apache, Java,
Redis, PostgreSQL and the build failed or hung in both rounds tried, after
which the runner stops trying: missing system calls (`signalfd`, shared
anonymous memory), or a crash of Carrick itself. The test scripts were
changed in several places to avoid Carrick's gaps, so that it reached the
thing being measured. It starts fastest by far, and its system calls are the
slowest.

Its time for reading the image's files is left out of the tables: `tar`
crashed there, and the first version of that test did not notice.

## Memory that macOS keeps (solved)

On 19 Dec 2026, after a day of tests, 22 GB of the Mac's 24 GB were wired:
macOS could not use them for anything else, and no process owned them. Only a
restart gave them back.

The cause is a bug in macOS that linoxs set off (`docs/upstream-bugs.md`, 15):
it keeps 544 bytes for good for nearly every executable mapping of shared
memory, and Linux made four for the stack of each new process or thread. With
one CPU the stacks were used again, and nothing was lost. Now the mappings are
not executable.

Wired memory afterwards, against before (`vm_stat`; samples in
`results/memory/2026-12-19-wired/`):

| | before the fix | after |
|---|---:|---:|
| The Linux test suite (1,626 tests, three VMs) | +2,399 MB | -23 MB |
| 200,000 threads | +365 MB | not measured; no records kept in 10,000 |
| All regression sets | -138 MB | +73 MB |

M4 Pro, 4 CPUs in the guest, 40,000 of each, median of 7, old and new in turn:

| | before | after |
|---|---:|---:|
| start and end a thread | 24.4 us | 19.1 us |
| `fork`, exit, wait | 48.3 us | 42.1 us |
| `vfork`, exit, wait | 21.1 us | 16.3 us |

`tools/memory/kept-test.py` (part of `tools/test-all.sh`) counts macOS's
records, so that this does not come back. `tools/memory/wired.py COMMAND` shows
wired memory before and after any command; differences up to about 120 MB come
and go by themselves.

Checked again that evening, as 16.6 GB were wired: 13.8 GB of it were those
records, 25 million. The Mac had started at 18:13 and the fix came at 19:08,
so the likely source is the old kernel, used in the hour between to find the
fault. The test sets run one at a time after the fix, `linoxs gui` included,
left none (19 sets; the number fell slightly during each). macOS gives the
old ones back only when it restarts.

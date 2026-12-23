# Plan

Last updated 22 Dec 2026. The design and milestone exit tests are in
`DESIGN.md`; this file is the working order of tasks, who does what, and where
each stands.

Where things stand, 21 Dec 2026: milestones M0 to M7 are done (4 KiB pages,
5.1, stopped at a spike: programs run with 16 KiB pages), and most later work.
Open: D.2 (VS Code, which needs trying by hand), D.5 (Mac sleep
and wake, a day of builds, a week of real use), G.5 (a browser with GPU
compositing), G.6 (by hand on the real screen), G.9 (sound against video,
recording) and L.1 (an idea for later). 22 Dec 2026: R.2 (ports by
themselves), R.3 (networks, which were B.5's last words), R.5 (`--restart`,
start at login), G.10 and R.8 (Compose files in one machine for each
project, the owner's choice) done. R.4 (FEX) was tried: it needs 4 KiB
pages (`docs/r4-fex.md`); the owner chose no 4 KiB kernel, and QEMU's user
mode runs amd64 programs on 16 KiB pages instead, about 13 times slower. 37 test sets (`tools/test-all.sh`), 22 Dec 2026: 34
pass in the run of all of them, with these to note: `net`, `memory` and
`watch` wanted `linoxs-perf:1`, which the store had lost (made again with
`bench/perf/image/build.sh`; then they pass, `watch` when not under the load
of the other sets); `flags` and `images` had checks older than R.3 and R.5
(brought up to date; they pass); `desktops` and `systemd` were cut off by the
run's 50 minutes, GNOME's install not answering. The cause, found and
fixed: under systemd, init's shutdown did not end the port watcher of R.2,
and waited the full 60 s for it; the next command gave up after 30 s. Now a
stop takes 1 s, and a command waits as long as a shutdown may take;
`desktops` passes again (28 checks). The same watcher also kept init's
descriptors, among them the socket where systemd says it is ready, so after
`systemctl reboot` the new systemd could not say so and nothing answered;
it now keeps none of them, and `systemd` passes again (all checks, Debian,
Ubuntu, Fedora, Alpine). `app` was not checked: it
takes a picture of its window, which needs the Mac's display awake, and the
display was asleep.

Rule from the brief: no milestone starts until the previous one's exit test
passes.

## M0: validate the premise

Exit test: at least one worthwhile workload that Carrick fails because it has
no real kernel. Otherwise stop and reconsider.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 0.1 | Survey machine, accept Xcode licence | owner | | done |
| 0.2 | Confirm HVF works with ad-hoc signing (`tools/hvf-check`) | Claude | 0.1 | done: passes |
| 0.3 | Verify the brief's claims against source and headers | Claude | | done, see DESIGN.md log |
| 0.4 | UML host-function inventory | Claude | | done, `host-inventory.md` |
| 0.5 | Propose candidate workloads | Claude | | done, `workloads.md` |
| 0.6 | Write workload harness (`bench/m0`) | Claude | | done; untested until 0.7 |
| 0.7 | Install Homebrew, Apple `container`, rustup | owner | | done (Homebrew still installing) |
| 0.8 | Confirm or edit the workload list | owner | 0.5 | accepted as run |
| 0.9 | Run harness on Apple `container` (real-kernel reference); fix the harness where it is wrong | Claude | 0.7 | done: all pass; 5-run medians and syscall counts in `m0-report.md` |
| 0.10 | Build Carrick at a pinned commit (`just build`), run harness on it | Claude | 0.7 | done at `1e600813`; blocked by a 98-exec limit, see `workloads.md` |
| 0.11 | Build the arm64 UML port in a Debian container and boot Alpine (`tools/uml-build`) | Claude | 0.7 | done: boots, 16K pages |
| 0.12 | Run the probe workloads on that UML build, to show the kernel we would ship can pass them | Claude | 0.11 | done: 6/7 pass, eBPF fails (no perf events on UML) |
| 0.13 | M0 report: results table, syscall rates, slowdown inputs for M1, go / stop recommendation | Claude | 0.9–0.12 | done: `docs/m0-report.md` |
| 0.14 | Go / stop decision; answer DESIGN.md open questions | owner | 0.13 | exit test met (owner, 18 Dec 2026: workload 07 counts); open questions 2-4 answered 19 Dec 2026 (macOS 26 minimum, research project, 0002 (a)); 1 answered by 0.8 and the go decision (noted 23 Dec 2026) |

0.12 is an addition to the brief's M0. A probe only counts if Carrick fails it
*and* the UML kernel passes it; otherwise linoxs would fail it too.

## M1: HVF trap prototype

Done 18 Dec 2026, run in parallel with M0 at the owner's request; merged into
`main`. Exit test passed (`spikes/hvf-trap/test.sh`, 25 tests). Trap round
trip 739 ns vs 79.5 ns native (`docs/m0-report.md`).

## M2: kernel boots on macOS (done 18 Dec 2026)

Exit test: the UML kernel, running as a macOS process, boots to mounting an
ext4 root and panics only because init cannot run. No user programs, no HVF.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 2.1 | Risk-2 spike: (a) Mach-O host loading an ELF kernel through a host-call table, vs (b) linking the kernel as Mach-O. Decision record 0003 | Claude | | done: (a), `docs/decisions/0003-elf-kernel-in-macho-host.md` |
| 2.2 | Kernel side: replace `arch/um/os-Linux` with a layer that calls the host through the chosen interface; patch series under `kernel/` | Claude | 2.1 | links: `CONFIG_UML_HOST_LINOXS` image is static-pie, no libc, 0 undefined symbols, 0 x18, only RELATIVE relocations, no W+X page (`tools/uml-build/linoxs-kernel.sh`); not yet run |
| 2.3 | macOS host layer (`host/os-darwin/`): files, memory, processes/helpers, tty, umid, util; the loader and `main` | Claude | 2.1 | done: all 129 downcalls, `build/host/linoxs`; `host/tests/test_host.c` |
| 2.4 | IRQ redesign (`host/os-darwin/`): signals, irq, sigio, time without `timer_create`, `F_SETSIG`, `signalfd` (kqueue + `EVFILT_USER`, see `host-inventory.md`) | Claude | 2.1 | done: setitimer timer, kqueue-watching irq thread raising SIGIO, sigsuspend idle (decision 0004 addendum 3) |
| 2.5 | Boot to "VFS: Mounted root", panic on init; script it as the M2 exit test | Claude | 2.2–2.4 | done: `tools/m2/boot-test.sh` PASS (5/5, ~0.4 s) |

The contract between them is fixed (decision 0004): `host/include/linoxs/hostabi.h`
(generated by `tools/hostabi/gen.py`; 120 downcalls at the start of M2, 129 at its end, 134 from M3; 41 upcalls) and
`host/include/linoxs/um_types.h`. 2.3 and 2.4 implement disjoint parts of
the downcall table and can be written and unit-tested on macOS without the
kernel, in parallel with 2.2.

## M3: first user process (done 18 Dec 2026)

Exit test: static BusyBox shell runs; fork, exec, pipes, signals and COW
tests pass (`tools/m3/exit-test.sh`).

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 3.1 | Probes: shm-backed guest RAM; host signals during `hv_vcpu_run` | Claude | | done: `spikes/m3-probes` (both answered, DESIGN verification log) |
| 3.2 | Backend boundary: `os_vm_*` downcalls, `mm_id->pid` as address-space id | Claude | 3.1 | done: decision 0005, contract version 2 (134 downcalls) |
| 3.3 | Host backend: VM, shadow tables (lifted `s1pt.c` + remap/unmap with TLB queue), shim with a resume entry, run/exit decoding, kicks from signals | Claude | 3.2 | done: `host/os-darwin/vm.c`, `s1pt.c`, `shim.S` |
| 3.4 | Kernel backend: `start_userspace`, `userspace()`, `map`/`unmap` | Claude | 3.2 | done: `kernel/overlay/arch/um/os-linoxs/backend.c` |
| 3.5 | Root with static BusyBox and test programs; exit test | Claude | 3.3, 3.4 | done: `tools/m3/`, PASS 5/5 |

## M4: single binaries (exit met)

Exit test: a static Go HTTP server and a dynamically linked program both
run (`tools/m4/exit-test.sh`); `linoxs run ./binary` with stdio, signals,
exit codes, host directories and outbound networking.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 4.1 | hostfs on Darwin (host directories) | Claude | | done: 25 downcalls, `host/os-darwin/hostfs.c` |
| 4.2 | `linoxs run`: CLI, guest init, stdio (console tty or `/dev/hostfdN`), exit codes, host signals, window size | Claude | 4.1 | done: decision 0006 |
| 4.3 | Dynamic binaries with `--root` (overlay on hostfs) | Claude | 4.2 | done: dynamic hello and Debian 13 bash |
| 4.4 | Static Go HTTP server | Claude | 4.2 | done: self-test 200/200 over loopback |
| 4.5 | eth0 datapath (kernel driver, socketpair, init config) | Claude | 4.2 | done: ping to `tools/m4/netpeer` |
| 4.6 | Userspace NAT `linoxs-net` (libslirp), outbound TCP/UDP/DNS, `-p` | Claude | libslirp (Homebrew) | done: `net/linoxs-net.c`; exit test 10/10 |

## M5: 4K pages and compatibility (tasks done; no CI yet)

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 5.1 | 4 KiB guest pages spike | Claude | | stopped at kernel vmalloc mappings; design in `docs/m5-4k-pages.md` |
| 5.2 | Measure 16 KiB compatibility first (owner, 19 Dec 2026) | Claude | | done: `docs/m5-16k-compat.md`. 1 failure in 2 wide roots (Alpine `fd`, jemalloc built for 4 KiB); 4 unrelated linoxs bugs found and fixed |
| 5.3 | Message instead of silent SIGSEGV for a misaligned ELF | Claude | | done: exec fails with ENOEXEC (ELIBBAD for the interpreter) and a kernel message; `linoxs run` says the program is built for smaller pages, exit 126 |
| 5.4 | LTP syscall, mm and IPC suites | Claude | | done: `docs/m5-ltp.md`. 1268/1626 pass, same as a 4 KiB reference VM; nothing that passes there fails on linoxs; 0 kernel crashes. Fixed user CPU-time accounting, syscall(-1) and unknown syscall numbers, `strnlen_user` on fault; fanotify and landlock enabled |

## M6: container images (exit met 19 Dec 2026)

Exit: alpine, nginx, postgres and node images run unmodified with
`linoxs run --image`.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 6.1 | Image store: pull, digests, cache, `load`, `images` | Claude | | done: decision 0007, `image/linoxs-image.swift` |
| 6.2 | Unpack layers into an ext4 file in a linoxs guest | Claude | 6.1 | done: `guest/unpack/`. debian:13, eclipse-temurin:21 and postgres:17 match Apple `container` file by file (type, mode, owner, links, sha256) |
| 6.3 | `linoxs run --image` with the image's config | Claude | 6.2 | done: `tools/m6/exit-test.sh` 12/12 |
| 6.4 | Exit images | Claude | | done: alpine:3 (`apk add curl`, HTTPS), nginx:latest (300/300 requests through `-p`, clean shutdown), node:22 (workers, zlib, HTTP, WebAssembly, npm), pulled from Docker Hub by linoxs; postgres:17 from a local copy (server, `-p`, SQL, clean shutdown) |
| 6.5 | 16 KiB sweep over popular images (`docs/m5-16k-compat.md`) | Claude | 6.4 | done: `tools/m6/sweep.sh`, 34 of 34 images pass; none has a page-size problem. MongoDB needed more address space: guest programs now get 127.5 TiB (was 1 TiB) |
| 6.6 | Namespaces and cgroups; try stock runc (shared with B.2) | Claude | 6.3 | done: all namespaces, user namespaces included; cgroup v2 at /sys/fs/cgroup; stock runc 1.5.3 and dockerd run (`tools/m6/docker-test.sh` 8/8). Our own runs stay one VM per image, without extra namespaces |
| 6.7 | Remove images and unused layers; registry logins | Claude | 6.1 | done: `linoxs rmi`, `linoxs login` and `logout`. Tested against registries on this Mac that work as Docker Hub does (tokens) and that want the password itself (`tools/m6/login-test.sh`), not yet with a real account |

## P: performance comparison (owner, 19 Dec 2026; next after 6.6)

Targeted tests on linoxs, Carrick and Apple `container`, same images, same
work: the M0 comparison had one syscall and one HTTP figure.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| P.1 | Suite `bench/perf/`: start-up, disk (sequential, random, metadata; image filesystem and Mac directory), network (throughput, small requests, connections), HTTP (nginx, httpd), Java, Python, Node, databases, builds. Runs alone on the machine, repeated, medians with spread | Claude | | done: `bench/perf/run.py`, 16 tests, 81 figures |
| P.2 | Run on all three; report with method, what linoxs is slow at, and why | Claude | P.1, a Carrick build | done 19 Dec 2026: `docs/performance.md` |

Follow-ups it suggests, largest effect first:

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| P.3 | Copying between kernel and program: about 3.4 GB/s against 28 GB/s (`read_64KiB_dev_zero`). Find out why; it limits file reads, loopback and large HTTP responses | Claude | | done: `memcpy` moved one byte at a time; now arm64's own routines. File reads 7 to 11x, loopback 8x, fork and exec 2.6x (`docs/performance.md`) |
| P.4 | Time without a system call (vDSO): `clock_gettime` costs 786 ns against 12 ns, and servers, Redis and Java call it constantly | Claude | | done: Linux's generic vDSO over CNTVCT_EL0; 10 ns. Redis 1.5x (pipelined 3x), Apache 1.4x, nginx and PostgreSQL 1.2x (`docs/performance.md`); test `tools/m3/tests/09-clock.c` |
| P.5 | Published ports: 1.8 to 4.6 Gbit/s through the NAT, against 23 to 53 | Claude | | done: 62.6 Gbit/s out of the guest and 78.7 into it with 4 CPUs; Apple's `container` 25 and 46.7. Published TCP ports no longer pass through the NAT (`os-linoxs/hostport.c`); what does (UDP, outbound) has packets of 32 KiB instead of 1.5, none dropped. Slower than before: many small requests to a guest with 1 CPU (28,700/s, was 36,900). Test `tools/net/exit-test.py`, numbers `docs/performance.md` |
| P.6 | Experiment: shared system call queue (idea from FlexSC, OSDI 2010). A program leaves its request in memory shared with the kernel and a kernel thread on another CPU answers it, so the call does not leave the VM (about 700 of its 750 ns). In stages, stopping when the figures say so: (a) measure passing a request between two cores and back on this Mac, program in the VM, against the 750 ns call; (b) record which calls nginx, Redis, Apache and PostgreSQL make, and how often another thread is ready to run; (c) a queue with simple waiting for one or two common calls, used through a modified C library, everything else by the normal path; measure speed and the cost of the busy core; (d) only if (b) and (c) justify it: run other threads while a call is pending, as virtual threads do. Exit: a written go or no-go with measurements | Claude | M7 (several CPUs) for (b) to (d) | (a) done: 73 ns there and back, against 674 ns for a call that leaves the VM (`docs/syscall-queue.md`). (b) done: leaving the VM is 19 to 39% of the servers' CPU time, so at most 1.2 to 1.5 times faster for a second busy core. No-go; (c) and (d) not done |
| P.7 | System call speed (owner, 20 Dec 2026), measured first. The owner asked for "the three options we discussed"; no such list was found in the documents or the recorded conversation. Routes on record: (1) the shared queue, P.6: no-go, at most 1.2 to 1.5 times faster for a second busy core; (2) answering cheap calls in the shim, 7.6: closed, 0.0 to 2.9% of real calls. **Owner, 20 Dec 2026: try (1) as a spike** (P.8). The aim behind it: system calls that do not leave the VM at all, which is the difficult part | Claude | | Measured: of 827 ns for `getppid`, leaving the VM and returning is 720 (87%), saving and restoring registers about 47, Linux and our host layer about 60. So making our own code faster can win at most about 13%; only not leaving the VM wins more. M4 Pro, macOS 26.7.3, 1 CPU, medians of 9 alternating rounds, while HandBrake used about 3 CPUs: quiet figures are lower (628 and 674 ns for the first two, `docs/syscall-queue.md`). `tools/syscalls/layers.py`, `results/perf/2026-12-20-syscall-layers/` |
| P.8 | Spike: the shared queue for system calls, stage (c) of P.6, reopened by the owner. Throwaway code, off by default: one or two common calls (`read`, `write`) of one program go through memory shared with a kernel thread on another CPU; all others take the normal path. Hard part: that thread must act for the program (its files, memory, credentials). Measure with the queue off and on, on a quiet Mac: ns per call, requests/s of Redis (one thread, so it should gain most) and nginx, **and the CPU time used for them**, also with nothing to do; compare with giving the same extra core to another nginx worker. Try a waiting thread that goes to sleep after a short while, so that an idle machine costs nothing. Also investigate (owner, 20 Dec 2026), if the queue's own figures are good: how programs get to use it without a changed C library, by rewriting their most common `svc` instructions when the code is loaded, so that Go's and static programs gain too. What is not rewritten takes the normal path, so a missed call is slower, not wrong. To answer: how to find the instructions safely, code made at run time (Java, Node), programs that read or check their own code, signals and debuggers in the middle of a rewritten call. Not pursued: the kernel inside the VM (what others do already), and programs as macOS processes (would not run any image). Exit: a table of speed gained against CPU used, which the owner reviews before anything is built in | Claude, then owner | P.7 | stages 1 and 2 built, 21 Dec 2026 (`LINOXS_QUEUE=1`, off by default). The way it works differs from P.6: Linux stays on its CPU's thread, and the program runs on a second thread that owns the vCPU. A program leaves a call in a line of its memory; Linux, watching it, does the call as if the program had trapped and writes the answer back, and the program goes on without leaving the VM. Before a signal, a switch to another task or changed mappings, the program is stopped and goes on the ordinary way. Measured: `getppid` 142 ns through the queue against 790 the ordinary way; 1 byte from /dev/zero 153 against 764; with 1 or 4 CPUs alike. Costs: every call that does not use the queue becomes about 270 ns slower (1063), and idle about 1.6% of a core more; while calls are made, two threads spin. Calculated, not measured: about 284 ns of core time per queued call against 790. Checks: the m3 and net sets with it on and off, the env set with it off (and on, before the fix below); a test with blocking calls, a signal and a fork on 1 and 4 CPUs. Found on the way: upstream bug 21, worked around for both modes. Not safe yet with other threads of the same program changing its memory on other CPUs, and `SA_RESTART` is not looked at. `results/perf/2026-12-21-syscall-queue/`. Stage 3, 21 Dec 2026, Redis and nginx with an `LD_PRELOAD` library (`tools/syscalls/qpreload.c`, `qservers.py`): with the mode on everything is slower and uses about twice the Mac's CPU per request (Redis GET 124k req/s off, 96k with its calls queued; nginx 99k off, 80k queued, at 26 against 67 µs of CPU per request). The queued calls win back part of what the mode costs every other call, never all. A second nginx worker with the queue off gives 152k. **Closed by the owner, 21 Dec 2026: "conclusive"**; the code stays in, off by default, and the rewriting of `svc` instructions is not pursued, since it only feeds the queue. Left for later if ever wanted: our own share of a call (registers and host layer, about 107 of 827 ns, so at most 13%). One variant not tried: two vCPUs per CPU, so that programs that do not use the queue keep the ordinary path and pay nothing |

## Backlog (not tied to a milestone)

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| B.1 | Return freed guest memory to macOS. Today `linoxs-vm` only grows towards `-m`: guest RAM is one MAP_SHARED shm object and `can_drop_memory()` says no (`host/os-darwin/mem.c`), so pages Linux frees stay resident on the Mac. Options to evaluate: free page reporting (`CONFIG_PAGE_REPORTING`) or balloon-style hints from the kernel to the host; on the host, a way to discard shm pages (`madvise` variants on shared mappings, `mach_vm_behavior_set`/purgeable memory, or anonymous guest RAM instead of shm), kept coherent with the `hv_vm_map` mapping. Exit: after a large allocation is freed in the guest, `footprint` of `linoxs-vm` drops accordingly. | Claude | | done: 2 GB used and freed goes from 2,155 to 121 MB within 6 s (`tools/memory/exit-test.py`), by free page reporting and `MADV_FREE_REUSABLE`, which works on the shared memory we have; no cost found in 25 benchmarks (`docs/performance.md`) |
| B.1a | Investigate: trim the guest's file cache when idle or when the Mac is short of memory. Cached files are not free pages, so B.1 alone does not shrink them. Options: `drop_caches`, or proactive reclaim (cgroup v2 `memory.reclaim`) from init, triggered by idleness or macOS memory-pressure events. Exit: measured `footprint` before and after, and the cost of re-reading, after a file-heavy run. | Claude | B.1, for the memory to reach macOS | done: the guest lets go of clean, unmapped file pages when macOS reports memory pressure and after 60 idle seconds. After reading 1.2 GB of files the VM goes from 1,534 to 182 MB; reading them again takes 1.27 s instead of 0.32 (2.04 the very first time). Same test as B.1. Real memory pressure was not provoked, only its signal |
| B.1c | `linoxs ls` and the Mac app show what an environment really takes (owner, 23 Dec 2026): they showed the process's footprint, which counts a page again for each mapping, so 15.8 GB for a machine of 12 GB that used 9.4 | Claude | B.1 | done 23 Dec 2026: `env_memory()` in `cli/env.c` asks macOS about each page of the machine's memory once (one in eight above 1 GB), without those given back; within 5% of the `footprint` tool's count (`tools/memory/ls-test.py`). Activity Monitor still shows the higher figure |
| B.1b | Investigate (owner's preferred direction): one shared file cache. Guest programs use macOS's cached pages directly, with no second copy in guest RAM, in the manner of DAX: the host maps the file and maps those pages into the VM. UML may suit this, since the kernel is already a macOS process; untested. Questions: does `hv_vm_map` accept file-backed mappings, and do they stay coherent and evictable; how to give file pages to guest page tables without `struct page` in guest RAM (FS_DAX-style, hostfs or ubd); 16 KiB alignment: images are ext4 files (decision 0007), so check whether file data inside `rootfs.ext4` starts at 16 KiB-aligned offsets and is contiguous per 16 KiB, which depends on the ext4 block size (4 KiB blocks do not guarantee it), and if not, whether to build images with 16 KiB blocks or bigalloc clusters, at what cost in size; read-only image files first, then writes, `MAP_SHARED`, truncation by the Mac (SIGBUS); cost of small maps vs `read()` copies. Start with a small HVF prototype outside the kernel. Exit: prototype result and a decision record with measured memory and read speed against today's hostfs. | Claude | | prototype done (decision 0011): `hv_vm_map` takes a file's mapping; contents right, changes seen, 3 MB of memory for a 512 MB file. Of the files in images only 29 to 52% lie so that they can be shared. With ext4's 16 KiB clusters 100%, for 19 to 33% more space; tested, not switched on. Next: Linux's side (DAX) (owner, 19 Dec 2026) |
| B.2 | Run dockerd (containerd, runc) inside linoxs. Enable and verify the kernel features it needs in the UML build: namespaces (pid, net, mount, uts, ipc, user), cgroup v2, seccomp, netfilter/nftables with NAT, bridge and veth, overlayfs as overlay2 storage. Storage persistence comes with the disk-image root (M6). Exit: `docker run --rm alpine echo ok` and a container with a published port work inside a linoxs run. | Claude | Environments (E.2) for persistence | exit met 19 Dec 2026 with the docker:dind image: run, build, published port, memory and CPU limits (`tools/m6/docker-test.sh`). /var/lib/docker must be a tmpfs (overlay cannot sit on overlay), so images are lost at exit; in an environment (E.2) /var/lib/docker is on its disk and images are kept between runs, no tmpfs needed. Open: `cpuset` needs M7; ip6tables `addrtype` |
| B.3a | Graphics, simple first: X11 apps shown on the Mac through XQuartz over the NAT (`DISPLAY=10.0.2.2:0`, XQuartz accepting TCP), documented and tested; fallback: Xvfb + VNC published with `-p`, viewed in Screen Sharing. Software rendering only. Exit: xterm and a GTK app from a Debian root open and take input. | Claude | XQuartz on the Mac (owner installs) | dropped for B.3b: the owner wants real windows, not X11 forwarding (19 Dec 2026) |
| B.3b | Native windows: Linux windows appear as Mac windows without XQuartz or VNC. A Wayland compositor/proxy in the guest; a Mac-side helper shows its surfaces with Metal from shared-memory buffers in guest RAM; input, clipboard, scaling and window management mapped to AppKit. Design doc first (protocol boundary, buffer sharing, helper licensing). Exit: a GTK or Qt app opens as a native, resizable Mac window with keyboard and mouse. | Claude | design decision | built (decision 0013): `linoxs gui NAME PROGRAM`, `window/`, `guest/init/windows.c`, `/dev/linoxs-share`. Thunar, PCManFM-Qt, Nautilus and foot open, resize, take mouse and keyboard; menus, drags, clipboard (`tools/window/window-test.py`). Open: the Mac's own mouse and keyboard, tried by hand; X11-only programs (Xwayland), input methods. Drags between programs and with the Finder, the Dock and Open With: 22 Dec 2026, `tools/window/drop-test.py`; with the real mouse, tried by the owner the same day |
| B.3c | Native GPU: guest Vulkan/OpenGL rendered by the Mac GPU (virtio-gpu/Venus-style command forwarding, Vulkan to Metal e.g. via MoltenVK). Exit: a GPU-accelerated app (vkcube, then a browser with GPU compositing) renders through Metal at usable frame rates. | Claude | B.3b | now G.4 and G.5 |
| B.4 | Docker CLI compatibility for `linoxs run` (owner, 19 Dec 2026): accept `docker run`'s flags and forms where they make sense. Done: `-p [ADDR:]HOST:GUEST[/tcp\|/udp]` (bind address, UDP); `-e NAME[=VALUE]`, `--env-file`, and the image's own environment (`ROOT/.linoxs/env`, written by `tools/m5/make-root.sh`), merged by name as docker does, so `--root temurin java` finds java; the image's working directory, user, entrypoint and command, with `-w`, `-u USER[:GROUP]` and `--entrypoint`. Then: the image as first word without `--image`, docker's option forms (`--x=y`, `-it`, `-p8080:80`), one-file `-v`, `--mount`, `--tmpfs`, port ranges, free ports, IPv6, `--network none`, `-h`, `--add-host`, `host.docker.internal`; what differs is listed in decision 0006. Test: `tools/m6/docker-flags-test.sh`. Exit: common `docker run` command lines work unchanged with `linoxs run`. | Claude | M6 for image options | done. Not supported: named volumes, `-d` |
| B.5 | Docker CLI compatibility as a whole, checked (owner, 19 Dec 2026); B.4 did `run` only. Building images is out of scope (`build`, `buildx`, `commit`; `build` since built in R.13). (a) Inventory: every docker command and option, marked the same / differs / refused / to do, with the reason; kept in the docs. (b) Decision record, with the owner's agreement: how docker's containers map to environments, and what to do where a word means something else here (`create`, `start`, `rm`, `ls` against `ps`, and a plain `run`, which docker keeps and linoxs does not); existing linoxs commands must not change meaning silently. (c) Fill the useful gaps; candidates: `run -d`, `--name`, `ps`, `exec`, `logs`, `inspect`, `cp`, `kill`, `wait`, `restart`, `stats`, `port`, `volume` (D.3a), `login`, `push`, `tag`, `save`, `--format`, `-q`. `network` goes with D.4. (d) A comparison test: the same command lines given to real docker (the CLI and daemon of `docker:dind`, which run inside linoxs) and to linoxs, comparing output, exit status and effect; differences must be listed in the inventory. Exit: every command and option is in the inventory, none is ignored silently, the comparison test passes, and a set of command lines from the documentation of 20 popular images runs unchanged but for the word `docker` | Claude, owner for (b) | B.4; D.3a for volumes | (a) done: `docs/docker-cli.md`, checked by `tools/m6/docker-inventory.py` against docker 29.10.2; `linoxs run` takes 41 of docker's 103 options (28 at first; (c) begun with those that do not depend on (b)). (b) done: decision 0012 (owner, 19 Dec 2026). (c) containers done: `run -d`, `--name`, `--rm`, `create`, `start`, `stop`, `restart`, `kill`, `wait`, `ps`, `logs`, `exec`, `attach`, `port`, `rename`, `rm`, `container prune` (`cli/container.c`). (d) done for these: `tools/m6/container-test.sh`, the same output and status as docker. `cp`, `inspect` (containers, environments, images, volumes) and `top` done, labels too. Health checks (`cli/health.c`) and `stats` (`cli/stats.c`) done, 20 Dec 2026. The documented command lines of 20 images run (`tools/m6/doc-commands.sh`); of them only `--restart always` was refused (done with R.5, 22 Dec 2026). That found two faults, now mended: `chown` in shared folders (decision 0006), and containers started in the user's home instead of `/`. `pause`, `unpause`, `update`, `tag`, `version`, `-P`, `--expose`, `system df` and the prunes done too (`cli/upkeep.c`); then `export`, `history`, `rmi` by ID and the usual options of `images` (`cli/images.c`), `logs`, `volume ls`, `--volumes-from`, `--label-file`, `--detach-keys`. 21 Dec 2026: `save` (real docker loads it), `import`, `push` (to a `registry:2` run by linoxs, and back) and `info` (`tools/m6/image-words-test.sh`). `diff` (compared with the image's layers). The last left as "to do", 22 Dec 2026: `--attach`, `--log-driver` and `--log-opt` (sizes and older files), `--ip`, `--link` (through a shared network) and `--mac-address` (`tools/m6/options-test.sh`, 24 checks); `--ip6` and `--link-local-ip` are refused, networks being IPv4 only |

## Environments (builds on M6; owner, 19 Dec 2026)

A named Linux system you run things in and that keeps its changes, like a
Wine prefix, managed with container-style commands: `linoxs create NAME
--image IMAGE`, `run NAME PROGRAM...`, `shell NAME`, `ls`, `rm NAME`.
Called an **environment**: "container" suggests disposable, "machine"
suggests something to look after.

Agreed with the owner:
- Changes persist by default; `linoxs run --rm --image IMAGE ...` is the
  throwaway mode.
- An environment is the shared, never modified image, its own writable disk,
  and saved settings (variables, user, memory, ports, shared folders).
- Starting and stopping is automatic: the first `run` starts the
  environment's `linoxs-vm`, later ones join it, and it stops when the last
  program exits. `start` keeps it running until `stop`. No daemon.

Constraint: two kernels must never mount the same writable disk, so each
environment has at most one `linoxs-vm`, enforced with a lock.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| E.1 | Decision record: where environments live on the Mac, disk format (likely a sparse ext4 image through ubd as the overlay's upper layer over the image), settings file, locking, and the command syntax: `run NAME PROGRAM` must not be ambiguous with today's `run PROGRAM` | Claude | M6 image storage | done: decision 0008. The disk is a clone of the image, not an overlay over it |
| E.2 | Persistent environments: `create`, `run`, `shell`, `ls`, `rm`, and `--rm`. One `run` at a time; a second says the environment is busy. Clean unmount on exit. Exit: a package installed in one run is there in the next; the disk passes `e2fsck` after a normal exit, and recovers after `linoxs-vm` is killed | Claude | E.1 | done: `tools/env/exit-test.sh`. A second `run` joins (E.3) rather than being told "busy" |
| E.3 | Join a running environment: init stays up and accepts more programs over a host channel, each with its own terminal or pipes, signals and exit status; the VM stops after the last one. Adds `start` and `stop`; `ls` shows status, memory and disk use. Exit: two terminals share one environment and see each other's processes; a server left running with `start` is reachable on its published port | Claude | E.2 | done: `tools/env/exit-test.sh` 23/23 |

## Development environments (builds on E and M7; owner, 19 Dec 2026)

Make environments good enough for daily development on a Mac, between WSL
(a lasting Linux system) and Docker (made from an image, one per project):
edit on the Mac, build, test and run inside. Several CPUs are M7. Intel
(amd64) images are out of scope.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| D.1 | File-change notifications: programs inside that watch a shared Mac folder (inotify: Vite, webpack, nodemon, `cargo watch`, `tail -f`) notice edits made on the Mac. First test what happens today; then likely macOS FSEvents passed to hostfs, which raises the Linux events. Exit: saving a file in a Mac editor triggers a reload in three common tools, with no polling; delay measured; a 10,000-file tree watched without trouble | Claude | E | done: before, a guest read the new contents but was never told of a change. Now macOS FSEvents go to hostfs, which raises the Linux events (`host/os-darwin/watch.c`, `fs/hostfs/hostfs_watch.c`). 13 ms from the write to the event; a tree of 10,000 files is watched in 0.01 s, and of 252,000 changes made in bursts none was missed. `node --watch`, `deno run --watch` and traefik reload within 0.23 to 0.49 s. Saves were made by a script in the ways editors do (in place, and by rename), not in an editor. Only `-v` folders that a program watches cost anything. Tests `tools/watch/exit-test.py`, `tools-test.py` |
| D.2 | Editor integration: VS Code over SSH into an environment. First try by hand: `sshd` inside, a published port, the VS Code server (glibc images). Then make it easy: one command that sets up the server, a key and an SSH config entry, changing the user's SSH config only when asked. Check the terminal, debugger, extensions and port forwarding; JetBrains Gateway if it needs nothing extra. Exit: open a project, edit, debug and run its tests from VS Code | Claude | E; better after M7 | partly done, 20 Dec 2026 (decision 0015, `tools/env/ssh-test.sh`): `linoxs ssh NAME` and `NAME.linoxs` for every SSH program, without a port or a service; terminal, SFTP and port forwarding tested with the Mac's own `ssh`. 21 Dec 2026: VS Code's open server (`gitpod/openvscode-server`) runs in linoxs and works from a browser: file tree, terminal, edit and save. Left: desktop VS Code over Remote-SSH (not installed on this Mac), its debugger and extensions |
| D.3 | Project setup file: a file in the project that describes its environment (image, folders, ports, variables, memory, CPUs, set-up commands), so that one command creates or starts it and a team can share it. Decide first: read the useful part of `devcontainer.json`, or a format of our own. Set-up commands come from the project, so show them before the first run. Exit: a fresh checkout to a working shell with one command | Claude | E; decision record | done, 20 Dec 2026 (decision 0017, `cli/project.c`, test `tools/env/project-test.sh`): `linoxs up` with a file of our own, `linoxs.conf`; shown and agreed to before the first run |
| D.3a | Named volumes, as Docker's: `-v NAME:GUEST` and `--mount type=volume` for environments and one-off runs, and `linoxs volume create`, `ls`, `rm`. They outlive the environment, so it can be made again from a newer image with its data kept. Today they are refused (decision 0006), and a Mac folder cannot keep Linux owners, which databases need. Likely each volume is its own sparse ext4 file in the store, attached through ubd. A new volume starts with the image's files at that path, owners included. One VM at a time may use a volume, enforced with a lock as for environments (two kernels must never mount one writable disk): a second is refused with a clear message, and so is `rm` while in use. Decide: attaching to an environment that is already running, default size and growth, `-v GUEST` without a name, `VOLUME` in images. Exit: PostgreSQL's data in a volume survives removing and re-creating its environment; the volume passes `e2fsck` after a normal exit and recovers after `linoxs-vm` is killed; the refusals are tested | Claude | E; decision record | done: decision 0010, `cli/volume.c`, `guest/init/volume.c`. Test `tools/env/volume-test.sh`: PostgreSQL in a re-created environment and after a killed VM, `e2fsck`, a copy cut short, the refusals. Speed in `docs/performance.md` |
| D.4 | Several services in one project (app, database, cache), as Docker Compose does. Decide first: Compose inside an environment through dockerd (B.2, should already work: test it), or our own linked environments, which need a network between them. Exit: a common app plus PostgreSQL plus Redis example runs with one command | Claude | D.3, D.3a, B.2 | done with docker's own Compose in an environment (test `tools/m6/compose-test.sh`, its files now in `tools/m6/compose-dind`); since R.8, `examples/compose` runs with `linoxs compose` instead (`tools/compose/example-test.sh`), and Docker in an environment is only the last resort for `build:`. First start 19 s with pulling and building, later ones 3 s; the data outlives a killed VM. Linked environments of our own are not needed for this and were not made; B.5 may want them for `docker network` |
| D.5 | Reliability for daily use: long and repeated runs (a day of builds, Mac sleep and wake, full disk, killed processes) with no lost data or hangs; backup or export of an environment; clear error messages. Exit: a written list of what was tried and the result, and a week of real use on one of the owner's projects | Claude, owner | M7, D.1 | partly done (`docs/reliability.md`): full disk, killed programs, `linoxs copy`, `backup` and `restore`. Left: sleep and wake (`tools/env/sleep-test.py` is written, not yet run with a real sleep; the clock, which would have been behind afterwards, is set again since 23 Dec 2026: `clock-test.sh`), a day of builds, a week of real use |

Order: D.1 and the manual half of D.2 first: they show quickly whether this
is pleasant to use.

## G: graphics, like the Mac's own programs (owner, 19 Dec 2026; next)

Builds on `linoxs gui` (decision 0013), which draws with the CPU. Takes the
place of B.3c.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| G.1 | The program's icon and name in the Dock. The window program gets `set_app_id`; the matching `.desktop` file in the environment names the icon, which the icon theme has as PNG or SVG. The relay (`guest/init/windows.c`) finds it and sends it in a frame of its own; also `xdg_toplevel_icon` when a program gives one. Then `NSApp.applicationIconImage`. SVG: check whether AppKit reads what themes have. Exit: Thunar and Nautilus show their own icons in the Dock and the app switcher; a program without one gets a default. | Claude | | done, 19 Dec 2026: a Mac app for each program, with its name and icon, which can stay in the Dock and starts the program and its environment (decision 0013; `window-test.py`, hidden, through macOS's `open`). `xdg_toplevel_icon_v1` done 23 Dec 2026 (a window's own icon, by name or picture). A look at the real Dock: G.6 |
| G.2 | Dock menu: the open windows (macOS lists them by itself: check), "New Window" and the program's other actions from its `.desktop` file (`Actions=`), Quit. Exit: Nautilus opens a new window from its Dock menu. | Claude | G.1 (the `.desktop` file) | done, 19 Dec 2026: "New Window" and the program's actions; tested with Nautilus and Thunar by calling the menu's items. The list of windows and Quit are macOS's own, to be seen in G.6 |
| G.3 | Menu bar. First the Mac's standard menus that can be mapped: Edit (Undo, Cut, Copy, Paste, Select All, as the keys they stand for), Window, Full Screen. Then the program's own menus, where it publishes them on D-Bus: `org.gtk.Menus`/`org.gtk.Actions` (GTK) and `com.canonical.dbusmenu` (Qt, and GTK 3 with a module), whose owner Wayland names with KDE's appmenu protocol or `gtk_shell1`. Find out first which real programs publish anything; GNOME's have mostly no menu bar. Exit: PCManFM-Qt's menus work from the Mac's menu bar, or a note of why they cannot. | Claude | | done, 19 Dec 2026 (decision 0013, `window-test.py`): the menus of PCManFM-Qt and Kate (Qt), Mousepad (GTK) and, with `appmenu-gtk3-module`, Thunar and Geany; Edit for the others. KDE's appmenu protocol is not needed: Qt 6.8 does not use it. Tested by calling the menus' items; by hand in G.6 |
| G.4 | GPU, choosing the route: a design record first. The question is how Linux's drawing commands reach Metal. Candidates: Venus (Mesa's Vulkan over virtio-gpu, with virglrenderer and MoltenVK or KosmicKrisp on the Mac), with Zink for OpenGL; or gfxstream. To settle: whether UML gets a virtio-gpu device or a smaller driver of ours carries the same commands (`/dev/linoxs-share` and the one memory file help); blob memory that both sides map, with 16 KiB pages; what has to be installed or built on the Mac, and its licences; which Mesa the distributions ship. Exit: `vulkaninfo` in an environment names the Mac's GPU. | Claude; owner approves anything installed | | done, 20 Dec 2026 (decision 0014, `tools/gpu/gpu-test.sh`): Venus over its test socket, our own linoxs-gpu, KosmicKrisp (`brew install mesa`). Vulkan programs draw on the Mac's GPU, also in windows (`vkcube`, 60 a second); 34 to 45 times as fast as the CPU for pixels and triangles |
| G.5 | GPU, whole: buffers the GPU has drawn go to the windows without a copy (`linux-dmabuf`, IOSurface), with fences. Exit: `vkcube` and an OpenGL program at the screen's rate, and a browser with GPU compositing; measured against drawing with the CPU. | Claude | G.4 | mostly done, 20 Dec 2026 (decision 0014, `gpu-test.sh`): no copy; `vkcube`, OpenGL (2.1, when asked for) and GTK 4 at 60 a second, measured; limits on memory; linoxs-gpu in a sandbox. A browser with GPU compositing: R.12, 23 Dec 2026. OpenGL 3 waits for transform feedback in KosmicKrisp |
| G.6 | By hand on the real screen: the Mac's own mouse, keyboard, moving, resizing, full screen, two displays; a notification, its button, and macOS's question whether the app may show them (S.5). | Owner, then Claude | | tried by the owner by hand, 22 Dec 2026, no problems reported |
| G.7 | Linux programs in Spotlight and the Mac's Apps view (owner, 20 Dec 2026: after the GPU). `linoxs apps NAME` makes the Mac app (decision 0013) for every graphical program in an environment, not only those that were run, and puts them in `~/Applications/Linux`, where Spotlight looks; today they are in the hidden `~/.linoxs/envs/NAME/apps`. To settle: two environments with the same program; following `linoxs rename` and `rm`, as an app now reads its environment from its path; keeping up with installed and removed packages. Exit: Thunar, never run before, starts from Spotlight; removing the environment removes its apps. | Claude | G.5 | done, 20 Dec 2026 (decision 0013, `window-test.py`): `linoxs apps NAME`; the apps follow rename, rm and packages. Checked with the real Spotlight: GTK's Node Editor, never run before, was found and started. Seen by a person in the Apps view: in G.6 |
| G.8 | Programs that know only X11 (owner, 20 Dec 2026: after G.7), with Xwayland in the environment and nothing more on the Mac. First a trial of `xwayland-satellite`, which manages the X11 windows for compositors that do not: which Wayland extensions it needs that `window/server.m` lacks; whether the distributions package it, and its licence; titles, sizes, menus and pop-ups, the clipboard, Dock icons (`WM_CLASS`), sharpness at 2x. If it does not do, an X11 window manager of our own. Then `linoxs gui` starts it by itself when a program needs it. Exit: `xterm`, a GTK 2 program and a Java (Swing) program open as windows of their own, with working menus and clipboard, in `window-test.py`. | Claude | G.7 | done, 20 Dec 2026 (decision 0013, `window-test.py`): xwayland-satellite does it, without change to the compositor. Debian and Ubuntu do not package it, so `tools/guest/x11.sh` builds it and the environment gets it on the first X11 connection; only `xwayland` has to be installed. Tested in Debian 13 with xterm, GPeriodic (GTK 2) and Swing, and in Fedora 43 with xterm. X11 programs draw with the CPU |
| G.9 | Sound (owner, 20 Dec 2026: graphics without sound would be odd). Playing and recording through the Mac's own sound: PipeWire with its PulseAudio side in the environment, a small device or socket to a Mac-side player on Core Audio; volume, the Mac's chosen output (headphones, AirPods), and the microphone only after macOS has asked the user. Test: a tone played and recorded back, timing of sound against a video, and no crackle under load | Claude | G.5 | playing built: Linux's PipeWire to the Mac's Core Audio, checked sample by sample (`tools/env/sound-test.py`, decision 0018). Heard by the owner on 21 Dec 2026. PipeWire starts by itself, with and without systemd, for root and other users. Recording built and parked by the owner (21 Dec 2026), 2.5% too high through PipeWire (decision 0018). Two PipeWires playing at once under systemd: each its own pipe and stream, mixed on the Mac (22 Dec 2026). Left: timing against video |
| G.10 | Clipboard (owner, 20 Dec 2026). Mostly there since G.0: one clipboard between Linux windows and the Mac, text and pictures both ways (`window/mac.m`, Wayland data device and the Mac's pasteboard), also for X11 programs; text checked by `tools/window/window-test.py` (Wayland both ways, X11 both ways, Edit menu and Cmd-V). Pictures and Linux's second clipboard (select, then middle click, between Linux windows only) done and tested 21 Dec 2026 (`window-test.py`). Copying from a terminal program (OSC 52, which the Mac's Terminal does not take) done 22 Dec 2026: the client passes it to `pbcopy` in the Mac's Terminal (`cli/osc52.c`, `tools/osc52-test.py`); not in a throwaway `run -it IMAGE`, whose terminal is the kernel's console | Claude | | done |

Later, if wanted: input methods, sound.

## S: systemd and login services (owner, 19 Dec 2026)

Today linoxs's own init (`guest/init`) is process 1 in every environment, and
starts only what it is asked to. So `systemctl` does not work, packages'
services do not start, and desktop programs miss what a login gives them: each
`linoxs gui` has a D-Bus session and an `XDG_RUNTIME_DIR` of its own, and
Nautilus warns that it finds no UDisks, UPower or Avahi.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| S.1 | Decision record: how systemd and our init live together. Candidates: systemd as process 1, with our session server (decision 0008) as one of its services; or our init stays process 1 and systemd runs in a PID namespace of its own, where programs are then started. To settle: an option for each environment (`--init systemd`), off by default, so that containers and one-off runs stay as fast as they are; which images have systemd at all; how `stop`, `--rm`, exit status, published ports and shared folders work with it. Exit: agreed with the owner. | Claude, owner | | done: decision 0016, agreed 20 Dec 2026 |
| S.2 | systemd starts and is healthy. The kernel has cgroup v2, namespaces, autofs, fanotify and seccomp switched on; audit and PSI are off. To find out: what else it asks for, which units make no sense here (udev, network, clock, consoles) and are to be masked. Exit: in Debian, Ubuntu and Fedora, `systemctl is-system-running` says `running`; start and stop time and memory measured against today's init. | Claude | S.1 | done 20 Dec 2026: `create --init systemd`; figures in `docs/performance.md` |
| S.3 | Services: `apt-get install postgresql` in an environment, and it runs, also after `stop` and `start`; `systemctl`, `journalctl`, timers. A clean shutdown on `linoxs stop`. Exit: PostgreSQL, nginx and Docker as services, in the test. | Claude | S.2 | done 20 Dec 2026: `tools/env/systemd-test.sh`, with all three as services |
| S.4 | Logins: `systemd-logind` and PAM, so that `shell`, `run` and `gui` are sessions of a real user, with one `/run/user/UID`, one D-Bus and `systemd --user` for all of them. Then programs in different windows find each other (one Nautilus, not one for each command). An ordinary user, with `sudo`, made by `linoxs create`, as desktop programs do not want root. Exit: `loginctl` lists the sessions; two `linoxs gui` share a D-Bus; a user service runs. | Claude | S.2; `gui` (decision 0013) | done 20 Dec 2026, through logind but without PAM (decision 0016): `tools/env/systemd-test.sh` and `tools/window/window-test.py --systemd`. Owner, 21 Dec 2026: `run` and `shell` are the image's user unless `-u` names one (as they were; now tested) |
| S.5 | What desktops expect on top, as far as it means something here: portals (a file chooser, opening a link in the Mac's browser), notifications as the Mac's, the keyring, polkit. Exit: a list of what each does here, and opening a link and notifications working. | Claude | S.4 | done 20 Dec 2026, with the list in decision 0016; tested without showing them: how notifications look on the real screen is for G.6 |

S.4's ordinary user is done (20 Dec 2026, decision 0008), without systemd: `gui`
and `apps` use it. Whether `shell` and `run` should too is open.

## M7: several CPUs, then performance

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| 7.1 | Decision record: how CPUs share memory safely, interrupt each other and keep time | Claude | | done: decision 0009 |
| 7.2 | Build it: one host thread and vCPU per Linux CPU, up to 32; `--cpus N` on the CLI, saved with an environment. Default: as many as the Mac has performance cores | Claude | 7.1 | done |
| 7.3 | A test that provokes the races, and fails when the protections are switched off | Claude | 7.2 | done: `tools/m3/tests/10-smp.c`, run on 1, 4 and 11 CPUs (`NCPUS=n tools/m3/exit-test.sh`) |
| 7.4 | All earlier tests and LTP on several CPUs | Claude | 7.2 | done: all pass; LTP 1,296 PASS, 327 CONF, 2 BROK, 1 SIGNAL, no FAIL (one CPU before: 1,282 PASS, 10 FAIL). Nothing got worse; the three that do not pass did not before either |
| 7.5 | One CPU no slower than before; four CPUs against Apple container's four | Claude | 7.2 | done: `docs/performance.md`. One CPU is level in most figures, not all: PostgreSQL queries 13% slower (precise scheduler clock), 64 KiB reads and map/unmap about 20%, fork and exec 6% |
| 7.6 | Cheap system calls without leaving the VM (the shim answers them itself). Only the clock is so far (P.4). Measured first which calls real programs make | Claude | 7.5 | closed, not worth building: such calls are 0.0 to 0.9% of all in nginx, Redis, PostgreSQL, Apache and a build, 2.9% in Java (`results/perf/2026-12-19-smp/syscalls.txt`) |

## Later: after linoxs is finished (owner, 20 Dec 2026)

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| L.1 | reactoxs: the same hybrid for Windows. ReactOS's NT kernel as an ordinary macOS process, Windows programs in the VM, as UML does for Linux. Questions first: ReactOS has no user-mode version (it would have to be written, like UML's `arch/um`); its arm64 support is early; most Windows programs are for x86, so they would need an emulator too; how it compares with Wine (no Windows kernel at all). Start with a written study | Claude, then owner | linoxs finished | idea, not started |

## Roadmap: after the first release (owner, 21 Dec 2026)

Building images was out of scope (owner, 21 Dec 2026) until R.13 (owner,
23 Dec 2026). No prebuilt releases (owner): linoxs is built from source.

| # | Task | Who | Needs | Status |
|---|---|---|---|---|
| R.2 | Ports forwarded by themselves: a program in an environment that starts listening is reachable on the Mac's `localhost` without `-p`, as in VS Code and OrbStack. The published-port path (`os-linoxs/hostport.c`) exists; what is missing is noticing new listeners | Claude | | done 22 Dec 2026: init watches `/proc/net/tcp*`, the keeper has `linoxs-net` forward each to the Mac's 127.0.0.1 at run time; loopback-only listeners relayed; environments only (decision 0008) |
| R.3 | User-defined networks: `network create`, `--network NAME`, containers that reach each other by name, what Compose files need. On its own it does not run them: `docker compose` speaks Docker's API, which linoxs has not (that stays in an environment with Docker) | Claude | | done 22 Dec 2026: decision 0020; `tools/net/network-test.py`, 25 checks |
| R.4 | x86-64 images: Rosetta for Linux needs Apple's Virtualization framework, which linoxs does not use. Try FEX-Emu, an x86-64 emulator that is an ordinary arm64 Linux program, in an environment. A spike first. 22 Dec 2026: FEX's README names no page size, but Asahi Linux runs it in a microVM (muvm) to have 4 KiB pages, and programs here have 16 KiB (M5); installing it downloads from its PPA and an x86-64 RootFS, outside the owner's docker.io permission: asked | Claude | | **closed 23 Dec 2026 by the owner**: QEMU stays the way for amd64 images, for compatibility only (decision 0022); no FEX, no 4 KiB kernel. Spike done 22 Dec 2026 (`docs/r4-fex.md`): FEX dies at once on 16 KiB pages and would need a 4 KiB kernel. The owner's choice (22 Dec 2026): no 4 KiB kernel for x86-64. QEMU's user mode works on 16 KiB pages (Debian 13's qemu-user 10.0: a static busybox and a dynamic glibc `hello` for amd64 run, also through binfmt_misc), about 13 times slower than native for a shell loop (M4 Pro, 300,000 rounds: 2.52 s against 0.19 s). Built since as `--platform linux/amd64` (decision 0022) |
| R.5 | Start at login and `--restart`: a small launchd agent that starts chosen environments when the user logs in, and restarts containers that end | Claude | | done 22 Dec 2026: `--restart` with docker's four policies and waits (`cli/restart.c`), also `update --restart` and for environments; `linoxs autostart on` (launchd agent); `tools/restart-test.py`, 18 checks (decision 0012) |
| R.6 | Recording sound: the microphone, after macOS asks (parked in G.9) | Claude | | parked |
| R.7 | Desktop VS Code over Remote-SSH, tried by hand (D.2; not installed on this Mac) | owner | VS Code | tried by the owner by hand, 22 Dec 2026, no problems reported |
| R.8 | Compose files without Docker, one machine for each project: linoxs reads `compose.yaml` and starts one kernel; each service has its image's own disk, its own process and network namespaces, and reaches the others by name over a bridge inside that kernel (`/etc/hosts`). Published ports through the usual path; `ps`, `logs` and `exec` show each service. Separate network namespaces, not a pod's one, because many Compose files have two services on the same port; a pod mode could be an option. Networks between machines (R.3) stay, for services or containers in machines of their own. 22 Dec 2026: with R.3 done, a simpler way is open: one machine for each service, on a network of the project's, through the container code there is; more memory, less new code. Which one is the owner's choice | Claude | | done 22 Dec 2026, one machine for each project (the owner's choice): `linoxs compose`, decision 0021; `tools/compose/compose-test.py`, 19 checks, health checks and `depends_on` conditions included. Three services: one machine 192 MiB against 286 MiB for three |
| R.9 | linux/amd64 images, as Docker Desktop: `--platform linux/amd64` for pull, run, create and Compose's `platform:`, each program translated by QEMU's user mode, registered with binfmt_misc in amd64 machines only. Exit: the checks of decision 0022 pass, and the speed is measured | Claude | R.4 | done 22 Dec 2026, for compatibility only (decision 0022, `tools/amd64/amd64-test.py`, 20 checks): our QEMU with four fixes for 16 KiB pages and systemd (upstream bugs 23, 25 to 27) and one in our kernel (24); a shell loop 6.4 times as long as on arm64, start-up the same. Not: user namespaces, `ptrace` |
| R.10 | Mac files: a machine reaches only the folders it was given, also as root (hostfs could mount any Mac path); files opened from the Dock, with Open With or dropped are edited in place, not copied. Found 22 Dec 2026 when the owner noted that changes were not saved | Claude | | done 22 Dec 2026: `linoxs-vm` keeps the grants (`grant.c`) and refuses links anywhere in a path; `linoxs share`; decision 0023; `tools/env/hostfs-test.sh`, 27 checks; `drop-test.py`, 13. Costs 0–10% on hostfs calls. Also, found while measuring: `rm -r` of a folder in a share failed with "Directory not empty" (positions were entry counts, and each `getdents` opened the folder again); the kernel now keeps a directory's Mac stream open (kernel fork) |
| R.11 | Your Mac files in an environment: the Mac's home folder at its own path, with `~/Mac`, and the drives the Finder shows in `/Volumes`; on for desktops, a setting of each environment, a switch in the Linoxs app. One way: the environment's own files are seen with a Linux file manager (owner, 22 Dec 2026) | Claude | R.10 | done 22 Dec 2026: `--mac-files`, decision 0024; `hostfs-test.sh`, 34 checks; `app-test.sh`. Not tried: macOS's prompts for Desktop, Documents and removable drives |
| R.12 | Browsers on the GPU: Chromium and Firefox put pages together with the CPU, as both want a `/dev/dri` (and Firefox's WebRender OpenGL above 2.1, which Zink cannot give over KosmicKrisp 26.3.2 for want of transform feedback). Exit: Chromium in `linoxs gui` with GPU compositing and WebGL without readback, measured against the CPU; it still starts without a GPU | Claude; owner approves | G.5 | done for Chromium, Electron and Firefox, 23 Dec 2026 (decision 0025, `docs/gpu.md`, `browser-test.sh`): a virtio-gpu in the kernel, with linoxs-gpu as its device. Firefox too, the same day, but for WebGL 2 pages with transform feedback. Desktops (`linoxs desktop`) and browsers in them too. The device is there for `run`, `shell`, `exec` and `ssh` as well, without a window first (2 checks in `gpu-test.sh`). Open: transform feedback |
| R.13 | Building images (owner, 23 Dec 2026, reopening B.5's "out of scope"): `linoxs build` as `docker build`, and Compose's `build:`, with BuildKit (the owner's choice over Buildah) in a container for each build, fetched from Docker Hub, not shipped. Exit: the checks of decision 0026 pass, and the time of a build with and without the cache is measured | Claude | R.8 | done 23 Dec 2026 (decision 0026): `linoxs build` (`cli/build.c`), also `buildx build` and `image build`; Compose's `build:`, `up --build`, `compose build`. `tools/build/build-test.sh`, all checks pass; `compose-test.py`. Measured: 4.1 to 5.1 s without the cache, 1.8 to 2.2 s from it. linux/arm64 only |
| R.14 | The menu bar (23 Dec 2026, from the owner's "do them all"): the Linoxs app shows what runs in the menu bar, to open a terminal or desktop, stop, start, or stop all, also with its window closed | Claude | | done 23 Dec 2026: a `MenuBarExtra` in `app/Linoxs.swift`, its list from `linoxs ls` every 5 s; `--menu` prints it for `tools/app/app-test.sh` (3 checks, with two environments running). How it looks in the real menu bar: not yet seen by eye |
| R.15 | A larger disk for an environment (owner, 23 Dec 2026): `linoxs update --size SIZE NAME`, for one that is stopped; never smaller | Claude | | done 23 Dec 2026: `env_grow()` in `cli/env.c` runs e2fsck and resize2fs in a VM on a clone of the disk, which takes the disk's place at the end, so that a failure leaves it as it was; `tools/env/grow-test.sh` (14 checks). In the Linoxs app too: *Resize…* next to Disk (3 checks in `app-test.sh`). Named volumes since the same day: `linoxs volume update --size SIZE NAME` (`grow_disk()`, 7 checks in `volume-test.sh`) |
| R.16 | Memory and CPUs in the Linoxs app (owner, 23 Dec 2026) | Claude | | done 23 Dec 2026: two menus on an environment's page (`update -m`, `--cpus`), from its next start; `ls --format json` has `MemorySize` and `Cpus`; 3 checks in `app-test.sh` |

# How linoxs works, and why

An overview of the system as built. Each part links to the decision record
with the details. [DESIGN.md](DESIGN.md) is the brief it started from.

## The idea

Every other way of running Linux on a Mac puts a Linux kernel inside a virtual
machine. linoxs turns that inside out: **the Linux kernel is an ordinary Mac
program, and only the Linux programs run in the virtual machine**, a VM with no
kernel in it at all.

```
 ┌──────────────── one macOS process: linoxs-vm ────────────────┐
 │                                                              │
 │   Hypervisor.framework VM (no kernel in it)                  │
 │   ┌──────────────────────────────────────────────────────┐   │
 │   │  Linux programs, EL0, running natively on the CPU    │   │
 │   │  shim, EL1: a small piece of assembly                │   │
 │   └───────────────── system call, page fault ────────────┘   │
 │                           │ VM exit                          │
 │                           ▼                                  │
 │   Linux 7.2 kernel: User-mode Linux, arm64 port              │
 │   macOS host layer: threads, files, sockets, clock           │
 └──────────────────────────────────────────────────────────────┘
                     │ ordinary system calls
                     ▼
                   macOS
```

When a Linux program makes a system call, the CPU enters the shim, which saves
the registers into memory and leaves the VM. `hv_vcpu_run` returns in
linoxs-vm, and the Linux kernel, an ordinary function call away, handles the
call as it would on any machine. Then the program resumes.

**Why?** Mostly because it had not been done and we wanted to know if it could
be (see [Could a normal VM do this?](#could-a-normal-vm-do-this)). What it gives:

- A real Linux kernel, so everything Linux has works: namespaces, cgroups,
  overlayfs, netfilter, ptrace, BPF, systemd, Docker. Not an imitation of
  Linux's system calls (as WSL 1 or Carrick do).
- No VM to manage. Each run is a process that starts in a third of a second and
  is gone when it ends, with no daemon, no root and no VM size to choose.
- The kernel shares the process with the Mac side, so the Mac's memory,
  windows, sound and files are a function call away, not across a virtual
  device.

**What the VM is for.** Not to hold a kernel, as a normal VM does, but:

- **To catch every system call and fault** of the Linux programs and hand it
  to the kernel. That is its main job.
- **To keep programs inside their machine's memory.** Only the machine's RAM
  is mapped into the VM, and a program sees only what its own page tables map
  of it. The rest of the Mac process (the kernel's code, linoxs's own memory)
  is not in the VM at all.
- **To fix the machine's CPUs and memory.** A machine has as many CPUs as the
  VM has vCPUs (`--cpus`), and as much memory as its RAM region (`-m`; 512 MB
  for a run, 2 GB for an environment). These are real limits of a machine,
  like a computer's, not shares of one kernel as docker's cgroups are: `nproc`
  and `free` inside show them. They are set when the machine starts, so
  `linoxs update -m` and `--cpus` (`env update` for an environment) count from its next start. Memory that is
  not used is not taken from the Mac, and what is freed goes back.

**The price:** each system call leaves the VM and comes back, about 750 ns
where a VM's kernel takes 70. That is macOS's cost for a VM exit, and there is
no way around it short of putting the kernel back inside
([syscall-queue.md](syscall-queue.md) measured the options).

**Why the programs are not macOS processes too:** macOS takes for itself two
registers, the low addresses and the system calls that Linux programs count on,
and a request to a kernel in another process takes longer than leaving the VM
([0027](decisions/0027-programs-stay-in-the-vm.md)).

## The kernel

**User-mode Linux (UML)**, the port of Linux that runs as a program, in its
arm64 version by zalexdev, pinned at one commit
([0001](decisions/0001-pin-uml-arm64.md)). UML normally runs on Linux and
controls its programs with ptrace. linoxs adds a second host, macOS:

- `arch/um/os-linoxs`: what UML asks of its host (about 160 functions in
  `os.h`, [0004](decisions/0004-host-boundary-at-os-h.md)), done with macOS's
  calls in `host/os-darwin`.
- Programs run in the Hypervisor.framework VM in place of ptrace
  ([0005](decisions/0005-hvf-userspace-backend.md)).
- The kernel is built as an ELF file in a Debian container and loaded by the
  Mac program at start ([0003](decisions/0003-elf-kernel-in-macho-host.md)).
  Why: Linux's build cannot make a Mac binary, and this way the kernel needs
  no change of toolchain.

**Why UML and not LKL** (the Linux kernel as a library): UML already has
processes, page tables and a clean host boundary; LKL has none of them.

**Memory:** one shared region is the machine's RAM, mapped both in the process
and in the VM. Each Linux process has its own arm64 page tables, kept beside
UML's own (UML's tables are not in the hardware's format;
[0002](decisions/0002-shadow-stage1-tables.md)). Fork, copy-on-write and
shared memory stay Linux's own. Memory the guest frees goes back to macOS
within seconds.

**One VM per process, not one per Linux program**: macOS allows one VM per
process, and switching between Linux programs is then a change of page tables,
not of process. Several CPUs are several vCPU threads
([0009](decisions/0009-several-cpus.md)).

**Our own fork**, because the arm64 UML port had bugs that we fixed (copying
memory a byte at a time, among others), and it reads the time without a
system call through Linux's own vDSO.

## The programs on the Mac

| Program | What | Written in | Why separate |
|---|---|---|---|
| `linoxs` | the command: docker's commands, environments, `gui`, `ssh`, `desktop` | C | |
| `linoxs-vm` | one machine: the VM and the kernel | C, and Linux | one machine is one process |
| `linoxs-image` | pulls images, keeps them, makes disks | Swift | registries, JSON and the keychain are easiest from Swift |
| `linoxs-window` | the Wayland compositor, drawn with Metal | Objective-C | AppKit; a crash costs windows, not the machine |
| `linoxs-gpu` | Vulkan for Linux programs (Venus, from virglrenderer) on Mesa's KosmicKrisp | C | it loads Mesa; one process for each program, so a driver crash costs one |
| `linoxs-net` | the network: a userspace NAT | C, libslirp | a second TCP stack, kept out of the machine; it works on a CPU of its own |
| `linoxs-desktop` | `linoxs desktop` | shell | it only installs packages and runs `gui` |
| `Linoxs.app` | the Mac app | SwiftUI | it runs the `linoxs` command, nothing more |

**Why no daemon:** what one would do, keeping track of containers, is done by
files under `~/.linoxs` and locks. A running environment has a small keeper
process (part of `linoxs`) that holds its machine and its connections to the
Mac, and ends with it.

## Inside each machine

- **Process 1 is linoxs's own init** (`guest/init`, one static program), not
  the image's program. It mounts things, starts the programs it is asked to
  over a channel from the Mac, passes on signals, terminals and exit statuses,
  copies files for `cp`, and relays windows, sound and links. Why: the image
  need not have anything in it, and one connection does everything. With
  `--init systemd`, systemd is process 1 inside and our init stays beside it
  ([0016](decisions/0016-systemd.md)).
- **Disks** are ext4 in a file on the Mac, one per container or environment,
  made from the image by cloning a prepared one (APFS clones: no space at
  first, 12 ms) ([0007](decisions/0007-container-images.md),
  [0008](decisions/0008-environments.md)). Why not the Mac's file system: it
  ignores case and Linux owners.
- **Mac folders** are UML's hostfs, ported to macOS. Linux owners are kept
  apart from the Mac's, so files stay yours on the Mac
  ([0006](decisions/0006-linoxs-run.md)). Changes on the Mac reach inotify
  through FSEvents. A machine reaches only the folders it was given (`-v`,
  `--root`, `linoxs share`), also as root in it: `linoxs-vm` keeps the list
  and refuses symbolic links that lead out. Files opened from the Dock or
  with Open With have their folder shared at the same path, so they are
  edited in place ([0023](decisions/0023-mac-files.md)). An environment with
  `--mac-files` also has the home folder and the Finder's drives at their own
  paths ([0024](decisions/0024-mac-home-and-drives.md)).
- **Network:** outgoing connections through libslirp in `linoxs-net`.
  Published TCP ports are sockets that linoxs-vm holds itself, without the
  NAT, which made them 7 times faster.

## Windows, GPU, sound

```
 Linux program ── Wayland ──> relay, in the machine ── channel ──> linoxs-window ──> Metal
                              (passes bytes, knows no Wayland)       (the compositor)
 pixels: read from the machine's memory directly; they never cross the channel
```

- **Our own Wayland compositor on the Mac**, not X11 forwarding or VNC
  ([0013](decisions/0013-windows.md)). Each Linux window is an NSWindow, each
  program a Mac app with its own Dock icon and menu bar. Why: it is the only
  way for Linux programs to feel like Mac programs, and Wayland was made for
  a compositor that is not in the same place as the programs' kernel. X11
  programs go through Xwayland.
- **The GPU:** a virtio-gpu, `/dev/dri/renderD128`, whose device is `linoxs-gpu`.
  Vulkan calls go to it as Venus's protocol, through memory that both sides
  have, and run on the Mac's GPU through Mesa's Vulkan-on-Metal driver
  ([gpu.md](gpu.md), [0025](decisions/0025-browser-gpu.md)). So Chromium
  composites there too.
- **Sound:** PipeWire in the environment writes to a pipe; the keeper plays it
  with Core Audio ([0018](decisions/0018-sound.md)).
- **Desktops** are a desktop's own compositor (labwc, kwin, GNOME Shell) run
  as one Wayland program in one Mac window
  ([0019](decisions/0019-desktops.md)).

## Environments and docker's containers

One mechanism for both ([0008](decisions/0008-environments.md),
[0012](decisions/0012-docker-containers.md)): a named disk and its options. A
container is one with a main program; an environment one without, started
by the first program run in it and stopped after the last. Why docker's
commands: people know them, and their scripts carry over. Why environments:
docker's model throws work away; a development system should keep it.

**SSH without a port** ([0015](decisions/0015-ssh.md)): `ssh` runs
`linoxs ssh --stdio NAME` as its connection, which starts the environment if
need be and one `sshd` for that connection. Nothing listens on the Mac.

## Could a normal VM do this?

Yes, all of it. Nothing linoxs does needs the kernel outside the VM, and other
projects have done most of it with the kernel inside:

| linoxs | With the kernel in a VM |
|---|---|
| No daemon, one process per machine | libkrun and krunvm start a small VM for each command |
| Linux windows as Mac windows | a Wayland proxy over a virtual device, as ChromeOS does (sommelier, virtio-wl) |
| The GPU | the same: virtio-gpu and Venus, as krunkit does on the Mac |
| Sound | a virtual sound card (virtio-snd) |
| Memory given back to the Mac | balloon drivers and free page reporting |
| Mac folders and their changes | virtiofs; passing on changes is harder, and OrbStack does it |
| Ports, SSH, environments, docker's commands, desktops, the app | do not depend on where the kernel is |

And system calls would be about ten times faster.

What the design gives is convenience, not features:

- **One process holds it all.** The kernel reads a window's pixels, calls
  macOS or opens a Mac file directly, with no virtual device or protocol in
  between. That made Mac folders, windows and published ports quick to build.
- **The kernel is an ordinary Mac program.** lldb debugs it, Instruments
  profiles it, and its crash is a process's crash. The byte-at-a-time memory
  copy was found by profiling the kernel with the Mac's own tools.
- **No virtual hardware:** no devices to emulate, no drivers for them in the
  guest.

So the real answer to "why this way" is: because it had not been done, and we
wanted to know if it works and what it costs. It works; it costs system calls.
The features would carry over to a conventional VM.

## What we chose not to do

- **Put the kernel in the VM** (a normal VM): faster system calls, but it is
  what everyone else does, and it loses every reason above.
- **Translate system calls** without a Linux kernel (Carrick, WSL 1): fast to
  start, but every Linux feature has to be written again, and many never are.
- **A builder of our own:** `linoxs build` runs BuildKit, docker's own
  builder, in a container for each build ([0026](decisions/0026-build.md)).
- **x86-64 programs at speed:** amd64 images run under QEMU's user mode, for
  compatibility only ([0022](decisions/0022-amd64.md)).
- **Intel Macs and macOS before 26:** this is a research project.

## Where the code is

| | |
|---|---|
| `kernel/` | our kernel changes: an overlay of new files and a patch; the fork has them as commits |
| `host/` | the macOS host layer of the kernel, and `linoxs-vm` |
| `cli/` | the `linoxs` command |
| `image/` | `linoxs-image` |
| `guest/` | process 1, and what unpacks images |
| `window/` | `linoxs-window` |
| `gpu/` | `linoxs-gpu` |
| `net/` | `linoxs-net` |
| `app/` | `Linoxs.app` |
| `tools/` | builds and tests |
| `docs/` | this, decisions, measurements |

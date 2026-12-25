# linoxs

linoxs runs a real Linux kernel as an ordinary macOS process on Apple Silicon.
It needs no virtual machine with a kernel of its own, no daemon and no root.

Linux programs run natively on the CPU, at EL0, inside a Hypervisor.framework
VM with no kernel in it. When a program makes a system call or touches memory
it may not, the VM exits. The kernel then handles it: an arm64 port of
User-mode Linux (UML), running in macOS user space in the same process. See
[how it works, and why](docs/architecture.md).

> **This project was written by AI, and no person has reviewed its code.**
> Claude (Anthropic), working in Claude Code, wrote linoxs's code, tests and
> documentation, and its changes to the kernel. Its owner set the goals, made
> the main decisions and tried the results, and has not read a line of the
> code. That is on purpose: the owner sees AI tools as the future of software
> development, with people there for the specification and the big picture.
> The Linux kernel, the arm64 UML port and the other projects it builds on are
> their authors' own work: see [Licence](#licence). Judge linoxs by
> [its tests and measurements](#tests-and-measurements) and by
> [its status](#status), and do not rely on it to contain programs you do not
> trust: nobody has audited it for that.

## Why linoxs

Other ways to run Linux on a Mac (Docker Desktop, OrbStack, Colima, Lima,
Apple's `container`) start a virtual machine with a Linux kernel in it, and
run your programs in that. linoxs does not: the kernel is part of an ordinary
Mac process, and only your Linux programs run in the hypervisor. What follows
from that:

- **Nothing in the background.** No daemon, no VM to start or size, no root,
  nothing installed in the system (unless you ask for start at login). Each run or environment is one process you
  can see in Activity Monitor; when it ends, all of it is gone.
- **Memory goes back to the Mac.** Memory Linux programs free is returned to
  macOS within seconds, and the guest's file cache is dropped when macOS is
  short of memory: a program that used 2 GB and freed it leaves the process at
  121 MB ([measured](docs/performance.md#memory-given-back-to-the-mac)).
- **Linux programs are Mac apps.** Not X11 forwarding or a remote desktop: a
  Wayland compositor drawn with Metal. Each Linux program gets its own Mac app
  with its name and icon, its menus in the Mac's menu bar, a Dock menu, the
  Mac's clipboard, keyboard layout, notifications and Retina scaling. Vulkan,
  Chromium and Firefox run on the Mac's GPU, sound plays and records through the Mac. A program that
  another starts gets its own Dock icon too. `linoxs apps` puts them all in
  Spotlight and Launchpad. Files drag between Linux programs and the Finder,
  onto Dock icons, and open from the Finder's Open With, edited where they
  are on the Mac.
- **Whole Linux desktops**, Xfce, KDE Plasma or GNOME, each in one Mac window,
  with one command.
- **docker's commands, the same output**, for running images: most scripts and
  habits carry over ([what's the same, what isn't](docs/vs-docker.md)).
- **Environments that last**: a Debian, Ubuntu or Fedora system you install
  into once, with systemd if you want it, your folders shared, made in 12 ms
  and started in about 0.3 s. Each is an SSH host for editors, with no port
  opened. A project can describe its own (`linoxs.conf`, `linoxs up`).
- **Fast where development is slow elsewhere**: files of the Mac read 1.5 to 4
  times faster than in Apple's `container`, file changes on the Mac reach
  watchers in the guest in about 13 ms, and published ports carry 1.7 to 2.5 times
  as much data. Compiling, Java and databases run at the same speed.
- **A real Linux kernel**, 7.2, not an emulation of one: what runs on Linux
  runs here, including Docker itself and systemd.

The price: each system call costs about ten times what it costs in a VM, so
servers that make many small calls (nginx, Redis) are slower. See below.

## What it can do

- **Container images, docker's way, with no daemon**
  ([which commands](docs/docker-cli.md)):

  ```sh
  linoxs run -it debian:13 bash
  linoxs run -d --name web -p 8080:80 nginx
  linoxs ps; linoxs logs web; linoxs exec -it web sh; linoxs rm -f web
  linoxs compose up -d                # a compose.yaml, in one machine
  linoxs build -t my/app .            # a Dockerfile, with BuildKit
  linoxs network create app           # containers that find each other by name
  ```

  Images are arm64, as nearly all official ones are. An image with only an
  x86-64 version runs with `--platform linux/amd64`, under QEMU: for
  compatibility only, several times slower
  ([decision 0022](docs/decisions/0022-amd64.md)).

- **Environments** that keep their changes, with systemd if wanted:

  ```sh
  linoxs environment new dev debian:13 -v ~/src:/src
  linoxs shell dev
  linoxs ssh --config && ssh dev.linoxs      # for editors
  linoxs env share dev ~/Documents               # while it runs, at the same path
  linoxs env update --mac-files dev              # your home folder and drives
  ```

  A machine reaches only the Mac folders it is given, even as root in it
  ([why and how](docs/decisions/0023-mac-files.md)). Desktops get your home
  folder and drives at their own paths, and `~/Mac`
  ([0024](docs/decisions/0024-mac-home-and-drives.md)).

- **Linux programs as Mac apps**, and whole desktops:

  ```sh
  linoxs env run -u root dev apt-get install -y thunar
  linoxs gui dev thunar
  linoxs apps dev
  linoxs desktop new kde plasma && linoxs desktop kde 1440x900
  ```

- **A Mac app**, `build/host/Linoxs.app`: environments in a window, to start
  and stop, open a shell or a desktop, share a folder or your Mac files, make
  new ones; and in the menu bar, what runs, to open or stop.

**[Examples of every feature](docs/examples.md)** ·
**[Build](BUILDING.md)** ·
**[Compared with docker](docs/vs-docker.md)**

## How fast

Measured, not estimated: Apple M4 Pro, 24 GB, macOS 26.7.3, Apple `container`
1.8.0, the same Debian 13 image in both, 4 CPUs each, medians of three to five
rounds. Method, limits and all figures: [docs/performance.md](docs/performance.md).

| | linoxs | Apple `container` | |
|---|---:|---:|---|
| make -j4, 40 C files | 1.9 s | 1.9 s | same |
| Java: javac | 287 ms | 286 ms | same |
| Java: HTTP server and client | 10,652/s | 10,725/s | same |
| PostgreSQL, read only | 137,318/s | 79,263/s | 1.7x faster |
| nginx from the Mac, through a published port | 78,218/s | 50,348/s | 1.6x faster |
| Data through a published port, out | 62.6 Gbit/s | 25.0 Gbit/s | 2.5x faster |
| Read small files in a Mac folder (1 CPU) | 29,850/s | 7,737/s | 3.9x faster |
| Start and end a program | 0.31 s (8 CPUs) | 0.61 s | 2x faster |
| A file saved on the Mac, seen by a watcher inside | 13 ms | not passed on (one run) | |
| nginx, 1 KB page, inside | 143,631/s | 327,355/s | 0.44x |
| Redis SET | 125,392/s | 366,972/s | 0.34x |
| One system call | 796 ns | 73 ns | 11x slower |

Rows come from different sessions of the same day (see the sections of
performance.md). Docker Desktop, OrbStack and Colima were not measured.
Carrick, a third tool, was: it fails or hangs on most servers.

## Status

**A research project.** It works well enough to use day to day, but has not
had wide use, and parts depend on undocumented behaviour of macOS. Expect rough
edges.

## Requirements

- An Apple Silicon Mac with macOS 26 or later.
- Xcode or its Command Line Tools.
- To build the kernel and the guest programs: Apple's
  [`container`](https://github.com/apple/container) (they are built in Debian
  13 containers), and a case-sensitive disk image for the kernel source.
- `brew install libyaml`, to build (`linoxs compose` reads YAML with it; it is
  linked into linoxs, so it is not needed to run it).
- Optional: `brew install libslirp` for networking (without it, programs have
  no network), and `brew install mesa` for drawing on the GPU.

## Building

[BUILDING.md](BUILDING.md) has every step, in one file, including the
one-time setup (libraries, and the kernel source on a case-sensitive disk).
Once that is done:

```sh
make -s -j8 -C host                # the Mac programs, in build/host/
tools/guest/build.sh               # process 1 of the guest
tools/guest/build-unpack.sh        # what unpacks images
tools/guest/x11.sh                 # X11 programs (optional)
tools/uml-build/linoxs-kernel.sh   # the kernel, from /Volumes/linoxs-cs/linux
build/host/linoxs run -it alpine:3 sh
```

## Tests and measurements

`tools/test-all.sh` runs every regression set (49 of them, at the same
time). [Performance](docs/performance.md) compares linoxs with Apple's
`container` and Carrick, measured, with method and hardware. Results are in
`results/`.

## Documents

- [Build](BUILDING.md), [examples](docs/examples.md),
  [compared with docker](docs/vs-docker.md)
- [How it works, and why](docs/architecture.md)
- [Design brief](docs/DESIGN.md): what it started from, risks, how it was checked
- [Decisions](docs/decisions/): each design choice and why
- [Plan](docs/plan.md): what was done, what is left, and status; the
  [roadmap](docs/plan.md#roadmap-after-the-first-release-owner-21-dec-2026)
- [Docker's commands and options](docs/docker-cli.md), and which linoxs has
- [Problems found in other projects](docs/upstream-bugs.md), and how linoxs
  works around them
- [Reliability](docs/reliability.md), [system call speed](docs/syscall-queue.md)
- [Host-function inventory](docs/host-inventory.md): what UML needs from its
  host, and the macOS equivalent
- [Machine setup during development](docs/dev-setup.md) (history; to build, see BUILDING.md)

## Licence

GPL-2.0, as the Linux kernel it is built around: see [LICENSE](LICENSE).
Parts come from other projects under their own licences, listed in
[NOTICE.md](NOTICE.md).

The kernel is a fork of
[zalexdev/linux-um-arm64](https://github.com/zalexdev/linux-um-arm64) (arm64
UML), with the changes in [kernel/](kernel/README.md).

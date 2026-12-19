# linoxs

Run a real Linux kernel as an ordinary macOS process on Apple Silicon. Linux
programs run natively inside a kernel-less Hypervisor.framework VM; their
syscalls and page faults trap out to a User-mode Linux kernel in macOS
userspace.

Status: **M3 done**: Linux programs run. The UML kernel runs as a macOS
process and its processes run at EL0 under Hypervisor.framework: a static
BusyBox shell, fork/exec, pipes, signals and copy-on-write pass
(`tools/m3/exit-test.sh`). M0, M1 and M2 are done too.

M4 (done): `linoxs run [--root DIR] [-v HOST:GUEST] [-p HOST:GUEST] PROGRAM ARGS`
runs a Linux arm64 program like a Mac command: stdio, exit codes,
signals, terminals, host directories, dynamically linked programs given a
Linux root, outbound networking and published ports. Networking needs
libslirp (`brew install libslirp`); without it `linoxs` runs with no
network.

```
make -C host && tools/guest/build.sh && tools/guest/x11.sh && tools/uml-build/linoxs-kernel.sh
build/host/linoxs run ./some-linux-arm64-program args
```

M6 (in progress): container images, with no daemon. Images are kept in
`~/.linoxs`; a run never changes them.

```
tools/guest/build-unpack.sh
build/host/linoxs run -it debian:13 bash
build/host/linoxs images          # also: pull, load, rmi, login, logout
build/host/linoxs run -p 5432:5432 -e POSTGRES_PASSWORD=... postgres:17
build/host/linoxs run -v pgdata:/var/lib/postgresql/data -e POSTGRES_PASSWORD=... postgres:17   # keeps its data
build/host/linoxs run -d --name web -p 8080:80 nginx   # as docker's: ps, logs, exec, stop, start, rm
build/host/linoxs run -d --rm --name tmp redis         # deleted when it ends
```

An environment is a Linux system that keeps its changes (decision 0008).
It starts with the first program run in it and stops after the last:

```sh
build/host/linoxs create dev --image debian:13 -v ~/src:/src
build/host/linoxs run dev apt-get install -y git
build/host/linoxs shell dev      # in as many terminals as you like
build/host/linoxs start dev      # keep it running; linoxs stop dev
build/host/linoxs backup dev dev.tar.gz   # when stopped; linoxs restore dev.tar.gz dev2
build/host/linoxs ls
```

A project can describe its environment in a file `linoxs.conf` (decision 0017). The
smallest one is `image debian:13`; `setup` lines are commands to run once:

```sh
cd my-project && linoxs up         # shows the file and asks, makes it, opens a shell
linoxs up npm test                 # later: a program in it
```

Editors that work over SSH (VS Code's Remote-SSH and others), and `ssh` itself,
reach an environment as `NAME.linoxs` (decision 0015). No port is opened:

```sh
build/host/linoxs ssh dev          # log in; the first time, installs an SSH server there
build/host/linoxs ssh --config     # adds one line to ~/.ssh/config, for editors
```

Programs with windows open as windows of the Mac, drawn by Metal (decision
0013); menus, the clipboard and the keyboard layout are the Mac's:

```sh
build/host/linoxs run dev sh -c 'apt-get update && apt-get install -y thunar adwaita-icon-theme'
build/host/linoxs gui dev thunar
```

They run as an ordinary user with your name on the Mac and a home of their own,
made when first needed; files in shared folders are yours on both sides. `run`
and `shell` stay root's (`-u NAME` chooses). `sudo`, once installed, asks for no
password. An environment made before 20 Dec 2026 has no such user: there `gui`
runs as root unless told `-u`.

A program run this way gets a small Mac app, in `~/.linoxs/envs/NAME/apps/`,
with its own name and icon. "Keep in Dock" works: a click later starts the
environment and the program. Its actions ("New Window" and others) are in the
Dock's menu. `linoxs rm` removes the apps with the environment.

Programs that know only X11 work too, as windows like the others, if the
environment has Xwayland (Debian: `apt-get install xwayland`).

To have all of an environment's programs in Spotlight and the Apps view, in
`~/Applications/Linux`:

```sh
build/host/linoxs apps dev
```

They follow what is installed and removed later, `linoxs rename` and `linoxs
rm`. `linoxs apps --rm dev` takes them away again.

Vulkan programs draw on the Mac's GPU (decision 0014) if the Mac has Homebrew's
`mesa` and the environment has a Mesa with the Venus driver, as Debian 13's
`mesa-vulkan-drivers`. GTK 4 programs do so by themselves. Without these, the
CPU draws. OpenGL is the CPU's too, as the GPU has only OpenGL 2.1 and ES 2.0
here; for a program that needs no more, `linoxs gui -e LINOXS_OPENGL=gpu` is
much faster.

```sh
brew install mesa
build/host/linoxs run dev apt-get install -y mesa-vulkan-drivers vulkan-tools
build/host/linoxs gui dev vkcube --wsi wayland
```

Programs' own menus are in the Mac's menu bar: those of Qt programs by
themselves, those of most GTK 3 programs (Thunar) if the environment has the
package `appmenu-gtk3-module`. Others, such as GNOME's, have none and get an
Edit menu.

- [Example](examples/compose/README.md): an application, PostgreSQL and Redis with Docker Compose
- [Docker's commands and options](docs/docker-cli.md), and which of them linoxs has
- [Design](docs/DESIGN.md): architecture, risks, milestones, verification log
- [Host-function inventory](docs/host-inventory.md): what UML needs from the host, and the macOS equivalent
- [Candidate workloads](docs/workloads.md): what M0 will run on Carrick and Apple `container`
- [Decisions](docs/decisions/)
- [M0 report](docs/m0-report.md): results and recommendation
- [Plan](docs/plan.md): M0 tasks, who does what, status
- [Machine setup](docs/dev-setup.md)

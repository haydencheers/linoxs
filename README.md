# linoxs

linoxs runs a real Linux kernel as an ordinary macOS process on Apple Silicon.
It needs no virtual machine with a kernel of its own, no daemon and no root.

Linux programs run natively on the CPU, at EL0, inside a Hypervisor.framework
VM with no kernel in it. When a program makes a system call or touches memory
it may not, the VM exits. The kernel then handles it: an arm64 port of
User-mode Linux (UML), running in macOS user space in the same process. See
[the design](docs/DESIGN.md) for how and why.

**Status: a research project.** It works well enough to use day to day. You
can run container images, keep Linux environments, and open Linux programs as
Mac windows with GPU drawing and sound. It has not had wide use, and parts
depend on undocumented behaviour of macOS. Expect rough edges.

## What it can do

- **Container images, docker's way, with no daemon.** Most of docker's
  commands and options, with the same output
  ([which ones](docs/docker-cli.md)):

  ```sh
  linoxs run -it debian:13 bash
  linoxs run -d --name web -p 8080:80 nginx
  linoxs run -p 5432:5432 -v pgdata:/var/lib/postgresql/data -e POSTGRES_PASSWORD=x postgres:17
  linoxs ps; linoxs logs web; linoxs exec -it web sh; linoxs rm -f web
  ```

  Docker Compose works too, against the Docker daemon run inside linoxs
  ([example](examples/compose/README.md)).

- **Environments**: named Linux systems that keep their changes, can run
  systemd, and start on first use ([decision 0008](docs/decisions/0008-environments.md)):

  ```sh
  linoxs create dev --image debian:13 -v ~/src:/src
  linoxs shell dev
  linoxs update -v ~/notes.md:/home/me/notes.md dev   # files and folders, also later
  linoxs backup dev dev.tar.gz
  ```

  A project can describe its own in a file `linoxs.conf`; `linoxs up` makes
  it and opens a shell ([decision 0017](docs/decisions/0017-project-file.md)).
  Editors that work over SSH reach it as `dev.linoxs`, with no port opened
  ([decision 0015](docs/decisions/0015-ssh.md)):

  ```sh
  linoxs ssh --config      # once: one Include line in ~/.ssh/config
  code --remote ssh-remote+dev.linoxs /src    # not yet tried; see 0015
  ```

  VS Code's own server runs in it and works from a browser (file tree,
  terminal, editing):

  ```sh
  linoxs run -d -p 127.0.0.1:3000:3000 gitpod/openvscode-server
  ```

- **Linux programs as Mac windows.** A Wayland compositor drawn by Metal
  ([decision 0013](docs/decisions/0013-windows.md)), with X11 programs through
  Xwayland. The menu bar, the Dock, the clipboard and the keyboard layout are
  the Mac's. Each program gets a small Mac app with its icon, also one that
  another program starts:

  ```sh
  linoxs run dev apt-get install -y thunar
  linoxs gui dev thunar
  linoxs apps dev          # all of them in ~/Applications/Linux, for Spotlight
  ```

  Vulkan and GTK 4 draw on the Mac's GPU through Mesa's Venus and KosmicKrisp
  drivers ([decision 0014](docs/decisions/0014-gpu.md)). Sound from PipeWire
  plays on the Mac ([decision 0018](docs/decisions/0018-sound.md)).

- **Whole desktops in one window**: Xfce, KDE Plasma or GNOME, each nested
  in one Mac window, drawn by the processor
  ([decision 0019](docs/decisions/0019-desktops.md)):

  ```sh
  linoxs desktop new plasma-box plasma    # a few minutes, about 2 GB
  linoxs desktop plasma-box 1440x900
  ```

- **A Mac app**, `build/host/Linoxs.app`: your environments in a window, to
  start and stop, open a shell or a desktop, share a folder, make new
  environments and desktops. It runs the `linoxs` command next to it, and
  shows the command for what it makes.

## Requirements

- An Apple Silicon Mac with macOS 26 or later.
- Xcode or its Command Line Tools.
- To build the kernel and the guest programs: Apple's
  [`container`](https://github.com/apple/container) (they are built in Debian
  13 containers), and a case-sensitive volume for the kernel source
  ([machine setup](docs/dev-setup.md)).
- Optional: `brew install libslirp` for networking (without it, programs have
  no network), and `brew install mesa` for drawing on the GPU.

## Building

```sh
make -C host                       # the Mac programs, in build/host/
tools/guest/build.sh               # process 1 of the guest
tools/guest/build-unpack.sh        # what unpacks images
tools/guest/x11.sh                 # Xwayland support (optional)
kernel/apply.sh /path/to/linux     # onto a clean checkout of the pinned tree,
                                   # see kernel/README.md
KSRC=/path/to/linux tools/uml-build/linoxs-kernel.sh
build/host/linoxs run -it alpine:3 sh
```

The programs run from `build/host/`. Images and environments are kept in
`~/.linoxs` (or `$LINOXS_HOME`).

## Tests and measurements

`tools/test-all.sh` runs every regression set (31 of them, about 10
minutes). [Performance](docs/performance.md) compares linoxs with Apple's
`container` and Carrick, measured, with method and hardware. Results are in
`results/`.

## Documents

- [Design](docs/DESIGN.md): architecture, risks, how it was checked
- [Decisions](docs/decisions/): each design choice and why
- [Plan](docs/plan.md): what was done, what is left, and status
- [Docker's commands and options](docs/docker-cli.md), and which linoxs has
- [Problems found in other projects](docs/upstream-bugs.md), and how linoxs
  works around them
- [Reliability](docs/reliability.md), [system call speed](docs/syscall-queue.md)
- [Host-function inventory](docs/host-inventory.md): what UML needs from its
  host, and the macOS equivalent
- [Machine setup](docs/dev-setup.md)

## Licence

GPL-2.0, as the Linux kernel it is built around: see [LICENSE](LICENSE).
Parts come from other projects under their own licences, listed in
[NOTICE.md](NOTICE.md).

The kernel is a fork of
[zalexdev/linux-um-arm64](https://github.com/zalexdev/linux-um-arm64) (arm64
UML), with the changes in [kernel/](kernel/README.md).

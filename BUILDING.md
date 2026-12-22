# Building linoxs

Everything needed to go from a fresh clone to a working `linoxs`, in order.
Nothing else needs reading. There are no prebuilt releases: everyone builds.

Last checked on an Apple M4 Pro with macOS 26.7.3, Apple `container` 1.8.0,
and the Command Line Tools (not full Xcode) selected.

## Overview

linoxs has three parts, each built on its own:

| Part | Built with | Output |
|---|---|---|
| The Mac programs (`linoxs`, `linoxs-vm`, the app...) | `make`, on the Mac | `build/host/` |
| The Linux side (each machine's init, the image unpacker, QEMU for amd64 images, X11 support) | scripts, in Linux containers | `build/guest/` |
| The Linux kernel (User-mode Linux, arm64) | a script, in a Linux container | `build/uml-linoxs/linux.elf` |

`linoxs` finds the other two from where it is, so you build everything inside
the clone and nothing is installed system-wide.

## 1. What you need

| | |
|---|---|
| Mac | Apple Silicon (M1 or later). Intel Macs are not supported |
| macOS | 26 or later (Hypervisor.framework with 16 KiB pages) |
| Apple's developer tools | Command Line Tools (`xcode-select --install`) or Xcode: `clang`, `swiftc`, `make`, `python3`, `codesign`, `git` |
| Homebrew | [brew.sh](https://brew.sh), for the libraries below |
| Apple `container` | the signed `.pkg` from [github.com/apple/container/releases](https://github.com/apple/container/releases). Only for building: the Linux side and the kernel are built in Debian 13 and Fedora 43 containers. Not needed to run linoxs |
| Disk | about 25 GB free while building (kernel objects and build images); about 4 GB afterwards, plus your images and environments |
| Network | the builds download Debian and Fedora packages; the first `linoxs run` pulls from Docker Hub |

Libraries from Homebrew:

```sh
brew install libyaml       # required: compose.yaml (linked in, so needed only to build)
brew install libslirp      # strongly recommended: without it, Linux programs have no network
brew install mesa          # optional: GPU drawing (Vulkan, GTK 4) for Linux programs; about 1.8 GB
```

`libslirp` must be installed **before** you run `make`: the network helper is
built only when it is found. Mesa is only looked for when a program runs, so
it can be added at any time.

One-time setup:

```sh
sudo xcodebuild -license accept   # only with full Xcode, if you never accepted it
container system start            # Apple's container service; again after every restart of the Mac
```

## 2. Get the source

```sh
git clone https://github.com/haydencheers/linoxs.git
cd linoxs
```

All commands below are run from the top of this clone.

## 3. Build the Mac programs

```sh
make -s -j8 -C host
```

This writes everything that runs on the Mac into `build/host/`:

| | |
|---|---|
| `linoxs` | the command |
| `linoxs-vm` | one machine: Hypervisor.framework and the kernel's host side. `make` signs it ad hoc with the Hypervisor entitlement, so no developer account is needed |
| `linoxs-image` | pulls, stores and unpacks images (Swift) |
| `linoxs-window` | Linux windows as Mac windows (a Wayland compositor drawn with Metal) |
| `linoxs-gpu` | Vulkan for Linux programs, through Mesa on Metal |
| `linoxs-net` | the network; only built if libslirp is installed |
| `linoxs-desktop` | `linoxs desktop` (a shell script) |
| `Linoxs.app` | the Mac app (SwiftUI) |

If `make` stops with `linoxs needs libyaml to build`, run `brew install libyaml`.

Check that the Hypervisor works with ad-hoc signing on your Mac:

```sh
tools/hvf-check/run.sh            # expect PASS for the entitled build, HV_DENIED for the other
```

## 4. Build the Linux side

Each script runs a Linux container with Apple `container` and writes into
`build/guest/`:

```sh
tools/guest/build.sh              # required: each machine's init, linoxs-compose, and QEMU for amd64 images
tools/guest/build-unpack.sh       # required: turns image layers into disks
tools/guest/x11.sh                # optional: X11-only programs in linoxs gui (Fedora 43)
```

The first `build.sh` also builds QEMU's x86-64 user mode from Debian's
source (`tools/guest/qemu.sh`, a few minutes), which amd64 images run under;
later runs reuse it until its patch changes.

If `build.sh` fails at once, the container service is usually not running
(`container system start`). Its log is kept in `build/guest/build.log`.

## 5. Build the kernel

### 5a. A case-sensitive disk for the source

Linux's source has files whose names differ only in upper and lower case,
which the Mac's own disk does not keep apart. The source therefore lives on a
case-sensitive disk image inside the clone, which the scripts attach
themselves (hidden from the Finder) whenever they need it:

```sh
hdiutil create -size 40g -type SPARSEBUNDLE -fs "Case-sensitive APFS" \
    -volname linoxs-cs build/linoxs-cs.sparsebundle
tools/source-disk.sh              # attaches it at /Volumes/linoxs-cs
```

A sparse bundle takes only the room it uses. It stays attached until the Mac
restarts, or until `hdiutil detach /Volumes/linoxs-cs`. Running linoxs does
not need it.

### 5b. The kernel source

Clone linoxs's kernel fork. Its branch `linoxs` holds all of linoxs's
changes, one commit per topic, on top of the pinned arm64 UML tree:

```sh
git clone -b linoxs https://github.com/haydencheers/linoxs-linux-kernel.git /Volumes/linoxs-cs/linux
```

Use the branch `linoxs`: the fork's `main` holds only its first commit.

Alternatively, without the fork, build the same tree from the pinned upstream
source and the patch kept in this repository (`kernel/patches/` matches the
fork's `linoxs` branch):

```sh
curl -L -o /tmp/um.tar.gz \
  https://github.com/zalexdev/linux-um-arm64/archive/32e5e10b81d8882bdaf77b71e4106a941840c750.tar.gz
mkdir /Volumes/linoxs-cs/linux
tar -xzf /tmp/um.tar.gz --strip-components 1 -C /Volumes/linoxs-cs/linux
kernel/apply.sh /Volumes/linoxs-cs/linux
```

### 5c. Build it

```sh
tools/uml-build/linoxs-kernel.sh  # writes build/uml-linoxs/linux.elf
```

By default the build container gets 8 CPUs and 12 GB of memory; set
`CPUS=` and `MEMORY=` (for example `MEMORY=8G`) to change that. The script
copies `kernel/overlay/` over the source before each build, so the source
needs no other preparation. The kernel's objects stay in the container
volume `linoxs-uml`, so later builds are quick; `container volume rm
linoxs-uml` gives that room back.

## 6. First run

```sh
build/host/linoxs run -it alpine:3 sh
```

The first run pulls the image from Docker Hub. To type `linoxs` anywhere, put
`build/host` on your `PATH`, or link the command into a folder that is on it:

```sh
ln -s "$PWD/build/host/linoxs" /opt/homebrew/bin/linoxs
```

The other programs are found next to the real file, through the link.

```sh
linoxs info                       # what there is, and the machine
linoxs system df                  # what takes room
open build/host/Linoxs.app        # the Mac app
```

Images, environments and volumes are kept in `~/.linoxs`; set `LINOXS_HOME`
to keep them elsewhere. [docs/examples.md](docs/examples.md) has an example
for every feature.

## 7. Updating

After `git pull`, rebuild what changed. Each step is quick when nothing in its
part changed, so after a pull you can simply run them all:

```sh
make -s -j8 -C host
tools/guest/build.sh
tools/guest/build-unpack.sh
git -C /Volumes/linoxs-cs/linux pull     # after tools/source-disk.sh, if the Mac restarted
tools/uml-build/linoxs-kernel.sh
```

Running machines keep the old programs until they restart (`linoxs restart
NAME`, or stop and start them).

## 8. Tests

```sh
make -C host test                 # the host's own unit tests
tools/test-all.sh                 # every regression set, at the same time
```

The full run makes its own store in `build/m6/store2` and pulls what it needs
from Docker Hub. The first time takes much longer than later ones: one set
installs three desktops (several GB), others install packages. Delete
`build/m6/store2` afterwards to give that room back. A few sets are known to
be flaky under heavy load (`containers`, `compose-machine`, `m3`), and `app`
needs the display awake; run a failing set again on its own before believing
it.

## 9. Troubleshooting

| Problem | Cause, and what to do |
|---|---|
| `linoxs needs libyaml to build` | `brew install libyaml`, then `make` again |
| Linux programs have no network | libslirp was not installed when you ran `make`: `brew install libslirp`, then `make -s -j8 -C host` |
| A guest or kernel build fails straight away | Apple's container service is not running: `container system start` |
| `build/linoxs-cs.sparsebundle is missing` | step 5a was skipped |
| `HV_DENIED` when a machine starts | `linoxs-vm` lost its signature (copied or edited): run `make -s -j8 -C host` again |
| GPU programs draw slowly or fail | Mesa is not installed: `brew install mesa` |
| The first open of Desktop, Documents, Downloads or a drive asks for permission | macOS's own privacy prompt for `linoxs-vm`; allow it once |

Overrides, for development: `LINOXS_VM`, `LINOXS_KERNEL`, `LINOXS_INITRD`,
`LINOXS_NET_HELPER` (`linoxs --help` has the rest).

## 10. Removing linoxs

```sh
linoxs apps --rm NAME             # for each environment whose apps you put in ~/Applications
rm -rf ~/.linoxs                  # images, environments, volumes
container volume rm linoxs-uml    # the kernel's objects
```

Then delete the clone (with `build/linoxs-cs.sparsebundle` in it; detach it
first with `hdiutil detach /Volumes/linoxs-cs`). If you used `linoxs ssh
--config`, delete the `Include` line it added at the top of `~/.ssh/config`.
Passwords from `linoxs login` are in the macOS keychain as "linoxs registry
login".

## Licences

linoxs is GPL-2.0 (`LICENSE`). `NOTICE.md` lists what it includes from
others (parts of virglrenderer, MIT) and what it uses without including
(libyaml and Mesa, MIT; libslirp, BSD-3-Clause; the Linux kernel, GPL-2.0).

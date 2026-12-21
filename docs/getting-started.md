# Getting started: set up, build, run

This takes a fresh clone to a working `linoxs`. Of the build, the kernel takes
longest.

## What you need

| | |
|---|---|
| Mac | Apple Silicon (M1 or later). Intel Macs are not supported |
| macOS | 26 or later (Hypervisor.framework with 16 KiB pages) |
| Xcode | Xcode, or its Command Line Tools: `clang`, `make`, `python3`, `codesign` |
| Apple `container` | [github.com/apple/container](https://github.com/apple/container/releases), the signed `.pkg`. The kernel and the Linux side of linoxs are built in Debian 13 containers with it. Not needed to run linoxs |
| Disk | About 25 GB while building (the kernel's objects and the build images); about 4 GB afterwards, plus your images and environments |

Needed, with Homebrew ([brew.sh](https://brew.sh)):

```sh
brew install libyaml       # reading compose.yaml (linoxs compose); linked in, so only for building
```

Optional:

```sh
brew install libslirp      # networking: without it Linux programs have no network
brew install mesa          # drawing on the Mac's GPU (Vulkan, GTK 4); about 1.8 GB
```

`libslirp` must be there when you build: `make` builds the network helper only
if it finds it. Mesa is only looked for when a program runs.

Accept Xcode's licence once if you never have: `sudo xcodebuild -license accept`.
Start Apple's container service once: `container system start`.

## 1. The Mac programs

```sh
make -s -j8 -C host
```

This builds everything that runs on the Mac into `build/host/`:

| | |
|---|---|
| `linoxs` | the command |
| `linoxs-vm` | the VM process: Hypervisor.framework and the kernel's host side. Signed ad hoc with the Hypervisor entitlement by `make` |
| `linoxs-image` | pulls, stores and unpacks images (Swift) |
| `linoxs-window` | the Wayland compositor drawn with Metal |
| `linoxs-gpu` | Vulkan for Linux programs, through Mesa on Metal |
| `linoxs-net` | the network (only with libslirp) |
| `linoxs-desktop` | `linoxs desktop` (a shell script) |
| `Linoxs.app` | the Mac app (SwiftUI) |

Check that the Hypervisor works with ad-hoc signing on your Mac:

```sh
tools/hvf-check/run.sh       # expect PASS for the entitled build
```

## 2. The Linux side

Built in Debian 13 containers, into `build/guest/`:

```sh
tools/guest/build.sh           # process 1 of every machine (guest/init)
tools/guest/build-unpack.sh    # what turns image layers into disks
tools/guest/x11.sh             # optional: X11 programs in linoxs gui (Fedora 43 container)
```

## 3. The kernel

Linux's source has file names that differ only in case, so it needs a
case-sensitive disk. linoxs keeps it in a disk image that its scripts attach
themselves:

```sh
hdiutil create -size 40g -type SPARSEBUNDLE -fs "Case-sensitive APFS" \
    -volname linoxs-cs build/linoxs-cs.sparsebundle
tools/source-disk.sh           # attaches it at /Volumes/linoxs-cs
```

Then the source. Either the linoxs kernel fork, if you have it as a git
repository (its branch `linoxs` has all changes, one commit per topic):

```sh
git clone -b linoxs <the kernel fork's URL> /Volumes/linoxs-cs/linux
```

or the pinned upstream tree with linoxs's changes applied:

```sh
curl -L -o /tmp/um.tar.gz \
  https://github.com/zalexdev/linux-um-arm64/archive/32e5e10b81d8882bdaf77b71e4106a941840c750.tar.gz
mkdir /Volumes/linoxs-cs/linux
tar -xzf /tmp/um.tar.gz --strip-components 1 -C /Volumes/linoxs-cs/linux
kernel/apply.sh /Volumes/linoxs-cs/linux
```

Build it (8 CPUs and 12 GB for the container by default; `CPUS=` and
`MEMORY=` change that):

```sh
tools/uml-build/linoxs-kernel.sh   # writes build/uml-linoxs/linux.elf
```

The objects stay in the container volume `linoxs-uml`, so the next build is
quick. `container volume rm linoxs-uml` gives the room back.

## 4. First run

```sh
build/host/linoxs run -it alpine:3 sh
```

The first run pulls the image from Docker Hub. Images, environments and volumes
are kept in `~/.linoxs`; set `LINOXS_HOME` to keep them elsewhere. You can put
`build/host` on your `PATH`, or link `build/host/linoxs` into it: the other
programs are found next to the real file.

```sh
build/host/linoxs info          # what there is, and the machine
build/host/linoxs system df     # what takes room
```

Overrides, for development: `LINOXS_VM`, `LINOXS_KERNEL`, `LINOXS_INITRD`,
`LINOXS_NET_HELPER` (`linoxs --help` has the rest).

## Tests

```sh
tools/test-all.sh               # every regression set, at the same time
make -C host test               # the host's own unit tests
```

The full run makes its own store in `build/m6/store2` and pulls what it needs
from Docker Hub. The first time takes much longer than later ones: the desktops
set installs three desktops (several GB), others install packages. Delete `build/m6/store2` afterwards to give the room back.

## Removing linoxs

```sh
build/host/linoxs apps --rm NAME   # for each environment whose apps you made
rm -rf ~/.linoxs                   # images, environments, volumes
container volume rm linoxs-uml     # the kernel's objects
```

then delete the clone. `linoxs ssh --config` added one `Include` line at the top
of `~/.ssh/config`; delete that line. Passwords from `linoxs login` are in the
macOS keychain, as "linoxs registry login".

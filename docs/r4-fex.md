# R.4 spike: x86-64 programs with FEX-Emu

Date: 22 Dec 2026. Status: stopped at a known wall, 4 KiB pages (M5). The
owner chose not to build a 4 KiB kernel for this; QEMU's user mode works
instead (end of this page). Closed by the owner on 23 Dec 2026, looked at
again and closed for good on 24 Dec
([decision 0029](decisions/0029-no-4k-pages.md)).

## Method

M4 Pro, 24 GB, macOS 26.7.3. An environment from ubuntu:24.04, as root:

```sh
linoxs create fex --image ubuntu:24.04 -m 4G
linoxs run -u root fex sh -c 'apt-get update && apt-get install -y software-properties-common squashfs-tools &&
    add-apt-repository -y ppa:fex-emu/fex && apt-get install -y fex-emu-armv8.4'
linoxs run fex FEXRootFSFetcher -y -x --force-ui=tty --distro-name=ubuntu --distro-version=24.04
linoxs run fex FEX ~/.local/share/fex-emu/RootFS/Ubuntu_24_04/usr/bin/uname -m
```

FEX 2612.1 from its PPA; the RootFS is FEX's Ubuntu 24.04 image (502 MB
compressed, 1.9 GB unpacked, in `~/.local/share/fex-emu/RootFS`). Both
downloads were allowed by the owner for this spike.

## What happened

- Installing works; `FEXRootFSFetcher` works with `--force-ui=tty` (without
  it, it tries a GTK dialog and there is no display).
- `FEX` prints `<jemalloc>: Unsupported system page size` twice and dies at
  once: SIGILL (status 132); under gdb, a jump to address 0. Nothing of the
  x86-64 program runs.
- FEX links jemalloc in, built for 4 KiB pages; programs here have 16 KiB
  (`getconf PAGESIZE`: 16384). jemalloc refuses to start and FEX does not
  check for that. No setting turns it off (none in the binary's strings).

## Why it is a wall, not a bug

FEX itself expects 4 KiB pages: an x86-64 program maps and protects memory
in 4 KiB pieces, and its ELF segments are aligned to 4 KiB. Asahi Linux,
on the same chips, runs FEX in a microVM (muvm) whose kernel has 4 KiB
pages for this reason. A FEX built without jemalloc would get past the
first crash and stop at the next 4 KiB assumption.

## What would make it work

A kernel with 4 KiB pages for programs. `docs/m5-4k-pages.md` studied it:
user memory is already mapped with a 4 KiB granule by linoxs's own stage-1
tables; what fails is the kernel's own vmalloc, which maps 4 KiB pages with
host `mmap` on a 16 KiB host. The design there (vmalloc in 16 KiB pieces,
kernel mappings gathered into 16 KiB) is not built. That is kernel work of
some size, and a 4 KiB kernel would be a second kind of machine (an option
for environments that need x86-64), so it is a choice for the owner, not a
step of this spike.

## Left behind

Nothing: the environment and its downloads were removed after the spike.

## QEMU's user mode instead

The owner's choice, 22 Dec 2026: no 4 KiB kernel for x86-64. QEMU's user
mode emulates one program at a time and does not mind 16 KiB pages. In a
Debian 13 environment, with Debian's `qemu-user-binfmt` (QEMU 10.0) and
`dpkg --add-architecture amd64`:

- `qemu-x86_64 /bin/busybox uname -m` (busybox-static:amd64): `x86_64`.
- `qemu-x86_64 -L / /usr/bin/hello` (hello:amd64, dynamic, glibc): runs.
- With binfmt_misc mounted and QEMU's entry registered, `/usr/bin/hello`
  runs as if it were native.
- Speed (M4 Pro, macOS 26.7.3): a busybox shell loop of 300,000 rounds,
  three runs each: 2.52 s for amd64 under QEMU, 0.19 s native arm64, about
  13 times slower.

Built into linoxs since, as `--platform linux/amd64`
([decision 0022](decisions/0022-amd64.md)).

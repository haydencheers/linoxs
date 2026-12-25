# 0006: How `linoxs run` runs one program

Date: 2026-12-18. Status: accepted for M4 (all of it is easy to change).

## Decision

**Three programs.** `linoxs` (cli/linoxs.c) is the user's command: it
parses options, starts the network helper, builds a kernel command line
and execs `linoxs-vm` (the host program with the kernel; renamed from
`linoxs`). The CLI links nothing from the host layer or the kernel
(DESIGN, licensing). `linoxs-net` is the userspace NAT, a separate
process (`net/linoxs-net.c`; links libslirp, BSD-3-Clause, and glib,
LGPL-2.1+).

**The guest side is an initramfs** (`build/guest/initramfs.cpio`, made by
`tools/guest/build.sh`) whose `/init` is `guest/init/linoxs-init.c`, a
static C program. No root image is needed for a static program.

**Everything crosses on the kernel command line.** The kernel passes
unknown `NAME=value` words to init as environment: `LINOXS_ARGV`,
`LINOXS_ENV`, `LINOXS_VOL`, `LINOXS_ROOT`, `LINOXS_CWD`, `LINOXS_HOSTFD`,
`LINOXS_NET`. Lists are comma-separated, elements percent-encoded,
because the command line is split on spaces. Limit: 4096 bytes
(`COMMAND_LINE_SIZE`); the CLI refuses longer.

**Root and directories.** Without `--root`, the guest root is an empty
tmpfs. With `--root DIR`, it is overlayfs: hostfs of DIR, read-only,
under a tmpfs upper layer, so a Linux root on the Mac is used but never
written. Volumes are hostfs mounts. The current directory is mounted at
its own path and is the working directory, so `linoxs run ./prog file`
finds both. A program path outside it is mounted read-only.

**stdio.** A terminal goes through the console tty (con0 = `/dev/tty0`:
line discipline, ^C, job control, window size via SIGWINCH). Anything
else goes through `/dev/hostfdN` (kernel `os-linoxs/hostfd.c`): the
host's own fd with pipe semantics (EOF, EPIPE + SIGPIPE, IRQ-driven
blocking, poll). A tty cannot stand in for a pipe: it echoes input, and
UML hangs the line up at the input's EOF. The CLI decides per fd with
`isatty`.

**Quiet by default.** The kernel's console is tty1, a null channel, so
not even emergency messages reach the terminal; `os_info` follows
`quiet`; the host prints one line if the kernel panics. `--debug` shows
everything.

**Signals and exit status.** Host SIGINT, SIGTERM, SIGHUP and SIGQUIT
go down a pipe to an IRQ in the kernel, which sends them to init, which
sends them to the program (a third SIGINT still ends linoxs at once).
The program runs as a session leader. Its exit status, 128+N for signal
N, 127/126 for exec failures as in shells, reaches the host through
`/proc/exitcode`.

**Network.** eth0 (`os-linoxs/net.c`) is Ethernet frames over a unix
datagram socketpair to the NAT, with slirp's addressing (guest
10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3). Packets are up to 32,752
bytes, and each end waits when the socket is full, so none is dropped.

*Changed 19 Dec 2026:* a published TCP port does not use the NAT. The CLI
listens on the Mac and the VM process inherits the socket; the guest kernel
accepts from it, connects to the program and passes the data
(`os-linoxs/hostport.c`). The program sees such connections come from the
guest's own address, 10.0.2.15; through the NAT it was the gateway, 10.0.2.2.
As before, a program that listens only on the guest's 127.0.0.1 is not
reachable. Published UDP ports are still the NAT's (libslirp hostfwd). When
ports are published the guest starts with `net.ipv4.tcp_tw_reuse` = 1, as all
these connections share one client address.

## docker run's options (plan B.4)

`docker run`'s command lines work with `linoxs run` unchanged where the
table does not say otherwise; `tools/m6/docker-flags-test.sh` runs them. The
first word is an environment if one has that name, else a program of this Mac
if it is written as a path (`./x`, `/x`, or a path that exists), else an
image, which is pulled if it is missing.

| docker run | linoxs run |
|---|---|
| `--opt=value`, `-it`, `-eA=1`, `-p8080:80` | the same |
| `-v HOST:GUEST[:ro]`, a directory or one file; `--mount type=bind`, `type=tmpfs`; `--tmpfs` | the same. `z`, `Z`, `cached`, `delegated`, `consistent` have no effect |
| `-v NAME:GUEST`, `--mount type=volume` | as docker, but one environment or run at a time can have a volume (decision 0010) |
| `-v GUEST` | accepted; the data goes where all changes go |
| `-p [[ADDR:]HOST:]GUEST[/udp]`, ranges, `[::1]:` | the same, but without ADDR only this Mac can connect (127.0.0.1 and ::1); docker listens on all interfaces. UDP: IPv4 only, HOST needed. At most 64 TCP ports. A free port that was chosen is printed |
| `-e`, `--env-file`, `-w`, `-u`, `--entrypoint`, `-h`, `--add-host`, `-m` | the same |
| `--cpus 1.5` | whole CPUs, rounded up |
| `--network none` | the same; other networks, `host` included, are refused |
| `host.linoxs.internal` | the Mac. Not Docker Desktop's `host.docker.internal` (owner, 25 Dec 2026); what needs that name takes `--add-host host.docker.internal:host-gateway`, as with Docker on Linux |
| `--rm` | as docker's with `--name` or `-d` (decision 0012). A run without those never keeps changes, with or without it |
| `-i`, `-t` | accepted. Input is always passed on, and the program has a terminal when linoxs has one |
| `--init`, `--privileged`, `-q` | accepted: it is so already. The program is root in a machine of its own |
| `--name` | as docker's: decision 0012 |
| `--label` | accepted, without effect |
| `-d`, `--restart` | refused; `linoxs create` and `linoxs start` keep something running |
| `--platform` | `linux/arm64` only |
| `--pull` | `missing` only; `linoxs pull` fetches an image again |
| `--cap-drop`, `--cap-add`, `--dns`, `--dns-option`, `--dns-search`, `--domainname`, `--group-add`, `--pids-limit`, `--read-only`, `--shm-size`, `--sysctl`, `--ulimit`, `--umask`, `--security-opt` | the same, carried out by init (`guest/init/settings.c`). Of `--security-opt`, `no-new-privileges`; there is no seccomp filter, AppArmor or SELinux. For a running environment they wait for its next start |
| anything else | refused, not ignored; every option of docker's is in `docs/docker-cli.md` |

## Owners in shared folders (20 Dec 2026)

Databases and web servers `chown` their data folder when they start, then give up
root. On macOS only root may give a file away, so that failed, and with it the
documented `-v /my/own/datadir:...` of PostgreSQL, Redis, MongoDB and nginx.

- `chown` in a shared folder is remembered beside the file, in the extended
  attribute `dev.linoxs.owner`, and Linux sees that owner from then on, in later
  runs too. On the Mac the file stays the user's own.
- What a program without root's rights makes is its own. What root makes shows
  as the Mac user's (501), as before.
- The file flag `nodump` marks files that have the attribute, so that others cost
  nothing: it comes with every `stat`. (It means "leave out" only to the old
  `dump` program.)
- Lost if a Mac program replaces the file by a new one, as many editors do when
  they save; then it is the Mac user's again. A file that its owner may not read
  (mode 0200, say) shows the Mac user too.

| Microseconds a file | Shared folder | Named volume |
|---|---|---|
| create, 1 byte | 80 | 16 |
| `stat`, not cached | 6.1 | 2.8 |
| `stat` of one with an owner of its own | 18 | 2.7 |
| `chown` | 43 | 2.3 |

(Apple M4 Pro, 24 GB, macOS 26.7.3, 20 Dec 2026; a Python loop over 5,000 files,
the median of 5, twice with the same result to within 3%. A video encoder was
using about 3 of the CPUs meanwhile, so an idle Mac may do better.)

Code: `host/os-darwin/hostfs.c`, `hostfs_new_owner` in the kernel. Checked by
`tools/env/owners.sh`.

## Not done

- The NAT links Homebrew's libslirp and glib dynamically, so
  `linoxs-net` runs only where they are installed. A distributable build
  would bundle or statically link them (licences: get advice first).
- Several terminals at once: only the first gets window-size updates.

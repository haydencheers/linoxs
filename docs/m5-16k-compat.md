# M5: how many Linux programs break on 16 KiB pages?

Date: 19 Dec 2026. Hardware: Mac mini M4 Pro, 24 GB, macOS 26.7.3.
linoxs kernel 7.2.0-rc4 (UML arm64, 16 KiB pages); reference: Apple
`container` VM, Linux 6.18.56, 4 KiB pages.

Question (owner, 19 Dec 2026): before building 4 KiB guest pages
(`docs/m5-4k-pages.md`), measure how much real software fails on 16 KiB.

**Answer: almost nothing.** In two distributions with a wide spread of
packages, one program failed because of the page size: Alpine's `fd`,
which embeds a jemalloc built for 4 KiB pages. The survey found four
linoxs bugs that had nothing to do with page size; all are fixed.
Recommendation: do not build 4 KiB pages now; measure again on real
container images at M6.

## Roots

Built by `tools/m5/make-root.sh` from local images, packages installed in
the container with the distribution's package manager:

| Root | Base | Packages | arm64 ELF files |
|---|---|---|---|
| `debian13-wide` | debian:13 | 349 | 1589 |
| `alpine318-wide` | Alpine 3.18.12 (registry:2) | 160 | 735 |

Both include Python, Perl, Ruby, Node, PHP, Lua, Tcl, Go, Rust, gcc, Java
(OpenJDK headless), git, Redis/Valkey, memcached, nginx, HAProxy, sqlite,
vim, emacs (Debian), tmux, gpg, ssh, gdb and strace.

## 1. Static: ELF segment alignment (`tools/m5/elfscan.py`)

A program cannot load on 16 KiB pages if a PT_LOAD segment's `p_vaddr`
and `p_offset` differ modulo 16 KiB. It loads but may be mis-protected if
segments with different permissions share a 16 KiB page.

| Root | ok | shared page | misaligned | smallest p_align |
|---|---|---|---|---|
| debian13 (base) | 655 | 0 | 0 | 64 KiB (all) |
| debian13-wide | 1589 | 0 | 0 | 64 KiB (all) |
| alpine318-wide | 735 | 0 | 0 | 64 KiB (all) |

Both GNU ld and lld default to 64 KiB maximum page size on aarch64, so
distribution packages are safe by construction.

Controls (`tools/m5/build-controls.sh`, gcc with
`-z max-page-size=4096`): the scanner flags the dynamic program and the
shared library as misaligned. On linoxs the misaligned program dies of
**SIGSEGV with no message** (exit 139), and glibc refuses the library
with "ELF load command address/offset not page-aligned". The static 4 KiB
builds happened to load: their text and data fall in different 16 KiB
pages.

## 2. Smoke tests (`tools/m5/smoke.sh`, `smoke-guest.sh`)

45 tests that exercise each program (a Go program with goroutines, a Rust
build, Java start-up, Python multiprocessing, Node allocating 2 million
objects, Redis set/get, memcached over TCP, gpg key generation, git
commit and gc, gdb and strace, jemalloc preloaded into `ls`, ...), run
under linoxs and chrooted in the reference VM.

| Root | linoxs (16 KiB) | reference (4 KiB) | Different |
|---|---|---|---|
| debian13-wide | 45 pass | 44 pass | gdb fails in the reference (ptrace is restricted in the container) |
| alpine318-wide | 42 pass, 1 fail, 2 skipped | 43 pass, 2 skipped | `fd` (below); gdb as above |

## 3. Sweep: every program with `--version` (`tools/m5/sweep-guest.sh`)

Every ELF in `/usr/bin` run with `--version`, looking for page-size
messages and signals: 369 programs in Debian, 132 in Alpine (most of
Alpine's commands are BusyBox links). Only `fd` reports a page-size
problem. The other flags were exit statuses 128-255 that the reference
gives too (`ssh`, `ip` and `git-shell` usage errors, `scalar`).

## The 16 KiB failure

`fd` 8.7 (Alpine): `<jemalloc>: Unsupported system page size`, then abort.
Rust programs that use the `tikv-jemallocator` crate compile jemalloc
into the binary with the build machine's page size. Debian's shared
`libjemalloc2` is built for 64 KiB and works. The file is correctly
aligned, so only running it finds this class.

## linoxs bugs the survey found (fixed)

| Symptom | Cause | Fix |
|---|---|---|
| Python `multiprocessing`: ENOENT | no `/dev/shm` | init mounts tmpfs on `/dev/shm` |
| tmux: "fork failed: No such file or directory" | no `/dev/pts` | init mounts devpts |
| `AT_HWCAP` = 0: programs told there is no FP, SIMD, atomics or crypto | macOS has no auxv; the kernel took HWCAP from it | `os_cpu_hwcap` (contract version 5): the host computes Linux HWCAP from the vCPU's ID registers (`hv_vcpu_config_get_feature_reg`); the kernel keeps its allowlist. Now `0x2fb3f7fb`, same features as macOS reports |
| gprofng: SIGILL on `mrs CNTFRQ_EL0` | `CNTKCTL_EL1.EL0VCTEN` clear: EL0 could not read the timer | set, as Linux does; M3 test `08-cpu.c` checks it |

## Not covered

- Container images from other publishers (M6): Alpine-based images with
  Rust tools are the likeliest place for more jemalloc-4K binaries.
- Android-style or hand-linked binaries with 4 KiB alignment; old
  binaries from before toolchains moved to 64 KiB.
- Programs that hard-code 4096 for `mmap`/`mprotect` arithmetic but pass
  `--version`: the smoke tests touch only some of them.

## Next steps

1. Done (plan 5.3): the kernel refuses a misaligned program before the
   point of no return (ENOEXEC, or ELIBBAD for its interpreter) and logs
   the segment; `linoxs run` prints "built for smaller pages than
   linoxs's 16 KiB" and exits 126. Guest init no longer uses `execvpe`,
   whose ENOEXEC fallback ran the binary through /bin/sh.
2. Done (plan 6.5), see "Popular images" below.
3. Return to 4 KiB pages (`docs/m5-4k-pages.md`) only if 2 finds a real
   share of failures. It found none in 38 images, so this stays parked.

## Popular images (19 Dec 2026)

`tools/m6/sweep.sh` pulls the arm64 images of `tools/m6/sweep.txt` and
runs one short test in each: a database answers a query, a compiler builds
and runs a program, a JIT runs hot code, a server answers a request. Some
tests are only a version check (traefik, influxdb, elasticsearch).
Hardware: M4 Pro, 24 GB, macOS 26.7.3; guest memory 3 GB.

**34 of 34 pass**, and so do the four M6 exit images (alpine, nginx,
postgres, node):

- systems: busybox, ubuntu, fedora
- databases and caches: redis (Debian and Alpine), valkey, memcached,
  mariadb, mysql, mongo, influxdb, elasticsearch
- languages: python (Debian with numpy, Alpine with numpy), ruby with YJIT,
  php with JIT, perl, go, rust, gcc, node on Alpine, bun, deno, erlang,
  julia, Java on Alpine
- servers and apps: httpd, caddy, traefik, haproxy, rabbitmq, grafana,
  nextcloud, wordpress

One failed at first, mongo, and not because of pages: its allocator
(tcmalloc) places memory all over a 47-bit address space, and linoxs gave
programs only 1 TiB. The kernel's range in the Mac process moved from just
under 1 TiB to just under 127.5 TiB (`host/os-darwin/loader.c`), which is
also the programs' limit.

This is a small choice of images with short tests, not proof for all
software. The one known page-size failure is still Alpine 3.18's `fd`.

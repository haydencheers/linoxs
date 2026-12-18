# M5: LTP syscalls and mm suites

Date: 19 Dec 2026. Hardware: Mac mini M4 Pro, 24 GB, macOS 26.7.3.

- **linoxs:** kernel 7.2.0-rc4 (UML arm64, 16 KiB pages, 1 CPU), guest
  memory 4 GB.
- **Reference:** an Apple `container` VM (CLI 1.8.0, Linux 6.18.56, 4 KiB
  pages, 4 CPUs, 4 GB), with LTP run chrooted into the same root.

LTP 20260930 was built from source in a Debian 13 container
(`tools/m5/make-ltp-root.sh`). The runtest files are `syscalls` and `mm`,
1626 tests; the IPC tests are part of `syscalls` (`syscalls-ipc` is a
subset). Runner: `tools/m5/ltp.sh linoxs|ref syscalls mm`.

## Result

| | PASS | CONF (skipped) | FAIL | BROK | killed by signal | kernel crash or hang |
|---|---|---|---|---|---|---|
| linoxs | **1268** | 330 | 11 | 16 | 1 | **0** |
| reference | 1268 | 315 | 13 | 28 | 2 | - |

**No test fails or breaks on linoxs that passes on the reference.** The
sum of test run times was 1337 s on linoxs and 1189 s on the reference
(not a benchmark: the two ran at the same time, and the reference had 4
CPUs).

Where the two differ:

- **20 skipped on linoxs, pass on the reference: missing features.**
  - NUMA, 6 tests: get_mempolicy01/02, mbind01, migrate_pages01,
    vma02/04.
  - hugetlbfs and huge pages, 4 tests: cachestat03, futex_wake04,
    memfd_create03/04.
  - BPF program types, 3 tests: bpf_prog05-07.
  - Two or more CPUs (M7), 2 tests: getcwd04, writev03.
  - perf events, 1 test: perf_event_open01.
  - kprobes, 1 test: fanotify25.
  - A 16 TB address space, 1 test: fork14 (TASK_SIZE is 1 TiB).
  - One fanotify flag combination, 1 test: fanotify20.
  - A kernel option, 1 test: fsetxattr02.
- **20 pass on linoxs, skipped or broken on the reference.** These are
  limits of running in a container chroot (acct, process_vm_*, reboot,
  timer namespaces, oom).
- **28 fail on both.** Mostly timer-precision tests (nanosleep01,
  clock_nanosleep02, poll02, select02, pselect01, epoll_wait02,
  futex_wait05), pidfd ioctls and setsockopt. These are not investigated
  yet.

### Rerun after the address-space change

19 Dec 2026, guest programs at 127.5 TiB instead of 1 TiB (plan 6.5), three
VMs sharing the list (`JOBS=3 tools/m5/ltp.sh linoxs syscalls mm`): 1269
PASS, 329 CONF, 17 BROK, 10 FAIL, 1 SIGNAL, no crashes. Three tests differ
from the table above:

- fork14 passes: it needs 16 TB of address space.
- clock_gettime03 broke, and is not a bug: it moves a clock back by some
  seconds, which Linux refuses (ERANGE) when the VM has been up for less.
  It passes later in a VM's life; with three VMs it ran early.
- poll02 passed; it is one of the timing tests that fail on and off, on
  the reference too.

### Rerun after the copy and clock changes

19 Dec 2026 (plan P.3, P.4), three VMs: 1282 PASS, 329 CONF, 10 FAIL, 4
BROK, 1 SIGNAL, no crashes. Eleven tests that were broken now run and
pass (pidfd ioctls, setsockopt, sendmsg03, bind06 and others; the kernel
gained user namespaces in between). One was new:

- msgstress01 broke with ENOMEM from fork. The host's pool for page tables
  was fixed at 64 MB, enough for some 1,700 processes; copying had become
  fast enough for the test to have more alive at once. The pool is now
  2 GB of address space, used as needed: 8,106 processes with 4 GB of
  memory, where Linux's own limit stops it. The test passes.

The failures left are timer-precision tests and prctl09 (also timing).

## Bugs found and fixed

The first run had 1238 passes on linoxs. The differences led to these
fixes:

| Symptom (LTP test) | Cause | Fix |
|---|---|---|
| User CPU time always 0 (times03); ITIMER_VIRTUAL never fires (setitimer01); CPU-time clocks don't advance (clock_gettime01) | UML builds the timer interrupt's registers with `is_user = 0`, so every tick is system time. Upstream UML has the same behaviour | The host marks a tick that arrives while the vCPU runs as a user tick, and keeps that through deferred ticks (`host/os-darwin/signal.c`) |
| `syscall(-1)` returns its first argument (syscall02) | glibc's `syscall()` zero-extends the number, so it arrives as 0xffffffff. Native arm64 handles it as an int (NO_SYSCALL, -ENOSYS); UML compared it as a long | Compare as an int (`UM_SEED_ENOSYS_BEFORE_TRACE`) |
| Unknown syscall numbers return argument 1 | UML's `handle_syscall` set no return value for numbers ≥ `__NR_syscalls`; on arm64, x0 is also argument 1 | Return -ENOSYS, as native's `do_ni_syscall` does |
| Bad string pointer gives ENOMEM, not EFAULT (request_key06) | UML's `strnlen_user` returned -EFAULT instead of 0, so `strndup_user` tried to allocate a negative length. Upstream UML bug | Return 0 on fault |
| landlock and fanotify tests skipped (22) | Not configured | `CONFIG_FANOTIFY`, `CONFIG_SECURITY_LANDLOCK` (`LSM="landlock"`) |
| Device-backed tests: ENOSPC | `/tmp` is a tmpfs of half the guest memory; 2 GB was too small for LTP's 300 MB images | LTP runs with `-m 4G`, like the reference |

Two of these (user CPU time, `strnlen_user`) look like upstream UML bugs
(not checked on x86). Like the `container export` problem below, they
are fixed or worked around in this tree only (owner, 19 Dec 2026: no
upstream reports for now).

## A tooling bug on the way

The first LTP root was exported with `container export` (CLI 1.8.0). In
the resulting tar, freshly linked binaries (sparse files: the linker
leaves a hole between text and data) had their data shifted back by the
size of the hole. Every LTP test then segfaulted, on both sides.
`tools/m5/make-root.sh` now writes the tar with GNU tar inside the
container. The Debian and Alpine survey roots were checked against their
package checksums: dpkg md5sums, 41,238 files; apk sha1, 15,728 files,
where only six config files differ and packages rewrite those at install.
Both are intact.

## Next

- Look into the shared timer-precision failures. They fail on both, but
  linoxs's timer goes through Darwin signals and could be measurably
  worse.
- Other suites (`fs`, `pty`, `sched`, `containers`, `cve`) as M5 and M6
  need them.

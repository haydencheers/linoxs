# Bugs found in other projects

Bugs found in projects linoxs builds on: the Linux kernel's UML code,
the third-party arm64 UML port, Apple's tools and others. The owner decided on 19 Dec 2026: record them
here and work around them in this tree, but **do not report them
upstream**. Each entry is written to be understood without knowing the
code: what goes wrong, why it matters, what we do about it, and how to
see it.

"Upstream" means the original project, as opposed to our copy of it.
"Confirmed upstream" means the bug was shown in the original project
itself, not only in our modified copy.

---

## 1. UML counts all of a program's CPU time as kernel time

**Project:** Linux kernel, User-mode Linux (UML) port, file
`arch/um/kernel/time.c` and the signal handlers in `arch/um/os-Linux/`.
**Found:** 19 Dec 2026, by LTP tests `times03`, `setitimer01` and
`clock_gettime01`. **Confirmed upstream:** no. The upstream code has the
same pattern, but it was not tested on stock UML.

**What goes wrong.** Linux keeps two CPU-time counters for each
program: time spent running the program's own code ("user time") and
time the kernel spent working for it ("system time"). The kernel
decides which counter to increase on each timer tick, about 100 times a
second: it looks at whether the CPU was running the program or the
kernel when the tick came. UML always says "kernel", so user time stays
at zero.

**Why it matters.**
- `time` and `ps` show programs using no CPU.
- Timers that count only a program's own CPU time (ITIMER_VIRTUAL)
  never fire, so a program waiting for one waits forever.
- CPU-time clocks don't move.

**Our fix.** The host knows whether the vCPU was running the Linux
program when a tick arrives, and it marks the tick accordingly
(`host/os-darwin/signal.c`).

**To see it:** run LTP's `times03` on a kernel without the fix. It
reports `tms_utime = 0`.

---

## 2. UML's `strnlen_user` returns an error code where callers expect 0

**Project:** Linux kernel, UML port, `arch/um/kernel/skas/uaccess.c`.
**Found:** 19 Dec 2026, by LTP test `request_key06`. **Confirmed
upstream:** no. The code is the same upstream, but it was not tested on
stock UML.

**What goes wrong.** When a program hands the kernel a text string, the
kernel first measures it with `strnlen_user`. If the pointer is bad, the
kernel's own documentation says this function returns 0, and the code
that calls it checks for 0. UML's version returns -14, the "bad
address" error number, instead. The caller takes -14 as a length,
treats it as a huge number, fails to allocate that much memory, and
reports "out of memory".

**Why it matters.** A program that passes a bad pointer gets the wrong
error: "out of memory" instead of "bad address". Programs and test
suites that check error codes go wrong. Nothing is corrupted.

**Our fix.** Return 0, as documented (in our kernel patch).

**To see it:** LTP `request_key06`, or `request_key()` with a pointer
into unmapped memory.

---

## 3. `container export` corrupts files with holes ("sparse files")

**Project:** Apple `container` CLI, version 1.8.0.
**Found:** 19 Dec 2026, when every LTP program crashed on start.
**Confirmed:** yes, by comparing the exported file with a fresh build
of the same program (see `tools/m5/make-root.sh`).

**What goes wrong.** Some files have "holes": stretches of zeros that
the filesystem doesn't store, which saves space. Programs freshly built
by a linker often have one between their code and their data.
`container export` writes such files into its tar archive wrongly:
everything after the hole is moved back by the size of the hole, while
the file keeps its correct total size. A program stored that way
crashes as soon as it starts.

**Why it matters.** Any root filesystem made with `container export`
can contain silently broken programs. Files installed by package
managers (apt, apk) have no holes and come out fine, which is why only
the LTP programs we compiled were affected.

**Our workaround.** `tools/m5/make-root.sh` builds the tar archive with
GNU tar inside the container instead of using `container export`. We
checked the earlier roots against their package checksums, and they are
intact.

**To see it:** in a container, compile any C program, `container
export` the container, extract the program and compare it with the
original (`cmp`). They differ.

---

## 4. arm64 UML port: an invalid syscall number "returns" its first argument

**Project:** the arm64 port of UML, `zalexdev/linux-um-arm64` (an
unmerged third-party project that we pin; decision 0001). The affected
code is in `arch/arm64/um/shared/sysdep/ptrace.h`, together with UML's
shared `arch/um/kernel/skas/syscall.c`.
**Found:** 19 Dec 2026, by LTP test `syscall02` and a small test
program. **Confirmed:** in our build of the port.

**What goes wrong.** A program asks the kernel for a service by number
(a "system call"). An unknown number should fail with "function not
implemented" (ENOSYS). On arm64, the register that carries the answer
back is the same one that carried the call's first input. The port only
writes ENOSYS into it in some cases, so in the others the program gets
its own first input back, which looks like success. Two cases:

- **Numbers too large to exist.** UML's shared code writes no answer
  for them at all. On x86 that's harmless, because there the answer
  register already holds an error; on arm64 it holds the first input.
- **Number -1.** The port does try to handle it, but compares the
  number the wrong way: glibc passes -1 as 4294967295, which native
  Linux reads as -1 and UML reads as a large positive number.

**Why it matters.** A program that probes for a system call the kernel
doesn't have (as many do, to choose a fallback) is told it worked. It
then behaves unpredictably.

**Our fix.** Both cases return ENOSYS, as native arm64 Linux does (in
our kernel patch).

**To see it:** `syscall(-1, 5)` or `syscall(5000, 5)` in C returns 5
instead of -1 with errno ENOSYS.

---

## 5. Apple `container` loses the modified time of some directories

**Project:** Apple `container`, version 1.8.0 (how it unpacks images).
**Found:** 19 Dec 2026, comparing our unpacked images with Apple's.
**Confirmed:** yes, against the timestamps stored in the image itself.

**What goes wrong.** An image records when each file and folder was last
changed. For some folders, `container` shows a different time from the
one recorded. In postgres:17, 116 entries differ; for every one, the
image's own record agrees with linoxs.

**Why it matters.** Very little: the files themselves are right. Tools
that compare folder times (some backup and build tools) could see a
change that is not there.

**What we do.** Nothing is needed. linoxs sets folder times itself after
each layer (`guest/unpack/linoxs-unpack.c`).

**To see it:** run `tools/m6/list-files.sh` in the same image under both
and compare the results.

---

## Ours, not upstream

These bugs were in linoxs's own code:
- the CPU's features weren't reported to programs (AT_HWCAP 0);
- programs couldn't read the CPU timer;
- `/dev/pts` and `/dev/shm` were missing.

They are described in `docs/m5-16k-compat.md` and `docs/m5-ltp.md` and
are not listed here.

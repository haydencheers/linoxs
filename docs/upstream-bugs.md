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

## 6. arm64 UML port: new program code may run as old code

**Project:** the arm64 UML port (and linoxs, which inherited it).
**Found:** 19 Dec 2026, while adding several CPUs, by our own test
(`tools/m3/tests/10-smp.c`, "newly written code runs as written").
**Confirmed upstream:** no. It was shown on linoxs with one CPU; the
port's code has the same gap, but was not tested on its own.

**What goes wrong.** An Arm processor keeps a separate copy of the
instructions it ran recently, the instruction cache. When memory gets new
code, somebody must tell the processor to forget the old copy. The kernel
has to do this when it loads a program into memory that held other code
before. The port never does.

**Why it matters.** A program can run instructions that belonged to a
different program: a crash or a wrong result, rarely and at random. Our
test provokes it on purpose: 176,447 of 176,911 pages ran old code. In
ordinary use we have not traced any crash to it.

**Our fix.** The kernel does what Linux does on real Arm machines: the
first time a page is used for code after it was written, the host clears
the instruction cache for it (`os_icache_sync` in `host/os-darwin/vm.c`).

**To see it:** run `10-smp` on linoxs commit `28420a6` or earlier.

---

## 7. UML's futex operations are not atomic

**Project:** Linux kernel, UML port, `arch/um/kernel/skas/uaccess.c`.
**Found:** 19 Dec 2026, by reading the code before adding several CPUs.
**Confirmed upstream:** no; from reading only, not shown by a test.

**What goes wrong.** Programs build their locks on "futexes": a number in
memory that the program and the kernel both change. For some operations
the kernel must read, compare and write that number as one step that
nothing can come between. UML does it as separate steps. It also reports
the value it read a moment earlier, not the one it compared.

**Why it matters.** With one CPU it is nearly harmless. With several, two
threads could both believe they hold the same lock.

**Our fix.** The kernel uses the processor's atomic instructions on the
number itself, and returns the value that was compared.

---

## 8. UML copies to and from programs without holding the page

**Project:** Linux kernel, UML port, `arch/um/kernel/skas/uaccess.c`.
**Found:** 19 Dec 2026, by reading the code before adding several CPUs.
**Confirmed upstream:** no. On linoxs with several CPUs and our protection
switched off, the test found 10,460 words written to the wrong place.

**What goes wrong.** To give a program data, UML looks up which page of
memory belongs to the program's address and then copies there. Between the
two steps, another thread on another CPU can give that page back, and the
kernel can hand it to a different program. The copy then lands in the other
program's memory.

There is a smaller relative: UML accepts a page it may write to without
marking it as changed. If the program had told the kernel it no longer
needs that page (`MADV_FREE`), the kernel may then throw the new data away.

**Why it matters.** Silent corruption of another program's memory. Only
with several CPUs.

**Our fix.** Each CPU announces which program's memory it is copying, and
a CPU that takes pages away waits for such copies to end
(`docs/decisions/0009-several-cpus.md`). Writes mark the page as changed.

---

## 9. UML re-reads the page table without a lock after a fault

**Project:** Linux kernel, UML port, `arch/um/kernel/trap.c`,
`handle_page_fault`.
**Found:** 19 Dec 2026, by reading the code before adding several CPUs.
**Confirmed upstream:** no; from reading only.

**What goes wrong.** After bringing in a missing page, UML looks at the
page table again to see that it is there. It does so without the lock that
keeps the table in place. With several CPUs the table can be changed or
freed at that moment.

**Why it matters.** At worst the kernel reads freed memory and crashes.
Only with several CPUs.

**Our fix.** The second look is gone. If the page is not there, the program
simply faults again.

---

## 10. UML tells the scheduler the time in steps of 10 ms

**Project:** Linux kernel, UML port, `arch/um/kernel/time.c`.
**Found:** 19 Dec 2026, by LTP test `getrusage04`, which began to fail with
several CPUs. **Confirmed upstream:** no; the code is the same upstream, but
it was not tested on stock UML.

**What goes wrong.** The scheduler shares the CPU between programs by
measuring how long each one ran. Linux lets each kind of machine supply an
exact clock for that (`sched_clock`). UML supplies one only for a special
test mode, so normally the scheduler uses a counter that moves 100 times a
second. A program that ran for a millionth of a second and one that ran for
nine thousandths look the same.

**Why it matters.** Programs share the CPU less fairly than they should.
With several CPUs, one can read the counter just before another moves it on;
a program's CPU time then stands still and later jumps by two steps.

**Our fix.** The scheduler reads the same exact counter as the rest of the
kernel.

**To see it:** run LTP's `getrusage04` with `--cpus 8` on a kernel without
the fix: 39 of 40 runs failed; with it, none of 40.

---

## 11. A connection can lose the start of its data when packets are dropped

**Project:** not settled. Either libslirp 4.9.8, the library that connects
the guest's network to the Mac's, or the Linux kernel. It is not shown which.
**Found:** 19 Dec 2026, by our own test (`tools/net/exit-test.py`).

**What goes wrong.** Networks may lose packets, and TCP has to notice and send
them again, so that a program gets everything in order or an error. In our
overload test (64 uploads and 64 downloads at once through a published port)
one connection began in the middle: its first 131,400 bytes, exactly 90
packets, were missing, with no error. Losing packets at random (up to 3%)
did not cause it in 832 transfers; overflowing the channel did.

**Why it matters.** Silent damage to data. It needed heavy load: 1 of 192
transfers in the run that shows it, with 3 more that never started.

**What we do.** No packet is dropped between the guest and the Mac any more:
when the channel is full, the sender waits (`net/linoxs-net.c`,
`os-linoxs/net.c`). That removes the cause; the bug itself is still there.
Published TCP ports also no longer pass through libslirp at all.

**To see it:** run 64 uploads and 64 downloads of 6 MB at once on linoxs
commit `86953be` or earlier.

---

## 12. macOS sometimes cannot say why it stopped a virtual CPU

**Project:** macOS, Hypervisor.framework (26.7.3, build 25G342, M4 Pro).
**Found:** 19 Dec 2026, by LTP test `msgstress01`. **Confirmed upstream:**
seen with Apple's own interface, but only from linoxs, not in a small program
by itself. So a mistake of ours in how we use it is not ruled out.

**What goes wrong.** linoxs runs programs on virtual CPUs. When Linux needs a
virtual CPU back, for example at a timer tick, linoxs asks macOS to stop it,
and macOS reports "stopped on request". Under heavy load it now and then says
"reason unknown" instead, which Apple's header says should not happen. The
program's registers were intact in the case we looked at.

**Why it matters.** linoxs took this for a fatal error and stopped the whole
Linux system, with all programs in it. With three VMs of 8 CPUs under full
load, 5 of 12 runs of one to three minutes ended so. An older build of ours
did the same, so it is not new.

**What we do.** We treat it like a stop on request
(`host/os-darwin/vm.c`, `note_unknown_exit`). If a system call was being
handed over at that moment, it is carried out and not lost. More than 1,000
such stops in a row are still an error.

**To see it:** run `msgstress01` from LTP in three VMs at once, on linoxs
commit `078594f` or earlier.

---

## 13. macOS's `pthread_kill` is not safe in a signal handler

**Project:** macOS, libpthread (26.7.3, build 25G342).
**Found:** 19 Dec 2026, by LTP test `setsockopt06`. **Confirmed upstream:**
seen in macOS's crash report, not in a small program by itself.

**What goes wrong.** A program can be interrupted at any moment by a signal,
and only certain functions may be used while handling one. The POSIX standard
lists `pthread_kill`, which sends a signal to a thread, among them. macOS's
version takes a lock inside. If the signal arrives while the thread holds that
lock, and its handler calls the function again, macOS ends the whole process
("Trying to recursively lock an os_unfair_lock").

**Why it matters.** linoxs's CPUs wake each other this way, also from their
timer tick. Linux and all programs in it were gone without a message (exit
status 137), in 5 of 27 runs of that test.

**What we do.** We make the system call below it directly, which takes no lock
(`host/os-darwin/smp.c`, `linoxs_cpu_signal`). It is exported by macOS but in
none of its headers, so a later macOS could change it. 64 runs since then: no
failure.

**To see it:** run `setsockopt06` from LTP in three VMs at once, on linoxs
commit `ded20de` or earlier.

---

## 14. UML starts a CPU too early if its wait ends early

**Project:** Linux, `arch/um/kernel/smp.c`, `uml_start_secondary`.
**Found:** 19 Dec 2026. **Confirmed upstream:** the code is upstream's; the
crash was seen on linoxs only.

**What goes wrong.** At start, each extra CPU sleeps until the kernel calls it.
Such a sleep may end early, and the code must then check whether it was really
called. This code does not. The CPU starts before its idle task and threads
exist, and the kernel crashes.

**Why it matters.** On Linux it would take a stray signal, which is rare. On a
Mac, Apple's header says, the sleep also ends early when the memory has been
swapped out. One start of a VM failed so in our tests, at a time when the Mac
was short of memory. That this was the reason is our conclusion; we did not
catch macOS doing it.

**What we do.** The kernel checks and sleeps again (our kernel fork). The host
part also does as Apple's header says and asks again
(`host/os-darwin/process.c`, `os_futex_wait`).

**To see it:** make `os_futex_wait` fail once for each thread. Without the
kernel's fix, 40 of 40 starts crashed; with it, none of 40.

---

## 15. macOS keeps memory for every executable mapping of shared memory

**Project:** macOS (its kernel). **Found:** 19 Dec 2026, macOS 26.7.3.
**Confirmed:** with a 40-line macOS program that uses no VM
(`tools/memory/exec-maps.c`).

**What goes wrong.** A program can ask macOS to make a piece of shared memory
visible at an address, and to allow running code from it. Nearly every time,
macOS makes two small records, 544 bytes together, and never frees them: not
when the mapping goes, and not when the program ends. Only a restart of the Mac
gives them back. No program is shown as the owner. Without permission to run
code nothing is lost.

**Why it matters.** Linux's kernel asks for four such mappings for the stack of
a new process or thread, and UML asks for permission to run code in all of them,
though nothing ever does. So each process cost the Mac 1.9 KB for good. The
Linux test suite, with a million processes in one of its tests, cost 2.4 GB
each time. After a day of such runs 22 of the Mac's 24 GB were gone.

**What we do.** The kernel asks for that permission only if it is built with
something that needs it (modules, generated code); ours is not
(`arch/um/kernel/tlb.c`, `kern_map`). Nothing is lost any more, and starting a
thread takes 19.1 us instead of 24.4, a process 42.1 instead of 48.3.

**To see it:** the comment in `tools/memory/exec-maps.c`.

---

## 16. Mesa's Venus driver reads for ever when its connection ends

**Project:** Mesa, the Vulkan driver for virtual machines ("Venus"), file
`src/virtio/vulkan/vn_renderer_vtest.c`, function `vtest_read`. Version
25.0.7 (Debian 13). **Found:** 20 Dec 2026, when a program asked for more GPU
memory than there is. **Confirmed upstream:** in Debian's unchanged driver
and by reading its code; newer versions were not looked at.

**What goes wrong.** The driver can talk to the program that does the drawing
over a socket. While it waits for an answer it reads from the socket until it
has enough bytes. When the other end has gone, reading gives "0 bytes", which
means that nothing will ever come. The driver does not know this case, and
tries again at once, for ever.

**Why it matters.** The Linux program hangs with one CPU core fully busy, in
place of ending with "lost connection to rendering server", as the driver does
for other errors.

Two related gaps, which are how that way was meant and not bugs: there is no
answer for "there is no memory", and the driver tells the program that it has
memory before it knows.

**What we do.** Nothing any more: since 23 Dec 2026 programs reach the GPU
through a virtio-gpu, and that part of the driver is not used (`docs/gpu.md`).
Before, the relay ended a program whose GPU connection was closed from the
Mac's side (`guest/init/windows.c` at `ba1e07e`).

---

## 17. UML tells a program the wrong place of a forbidden system call

**Project:** Linux kernel, UML, `KSTK_EIP` in `arch/um` (the arm64 port's
`asm/processor.h`; the x86 file has the same line). **Found:** 20 Dec 2026, when
Chromium's sandbox ended every page. **Confirmed upstream:** by reading only.

**What goes wrong.** A program can ask Linux to forbid system calls (seccomp)
and to get a signal when one is tried. The signal says where in the program the
call was. UML gives an address inside the kernel in its place. Filters that
look at that address get the wrong one too.

**Why it matters.** Chromium checks the signal's details, finds that they make
no sense, and ends its own process. Other sandboxes may do the same.

**Our fix.** The address comes from the program's saved registers (kernel fork,
`arch/arm64/um/asm/processor.h`). Beside it, debuggers can now read a thread's
TLS register (`NT_ARM_TLS`), which the arm64 port did not offer.

**How to see it.** `tools/gpu/trap.c`, which `gpu-test.sh` runs.

## 18. Venus passes on an extension that is its own

**Project:** Mesa's Venus (see 16), 25.0.7. **Found:** 20 Dec 2026, with
Chromium. **Confirmed upstream:** seen with Debian's unchanged driver.

**What goes wrong.** `VK_KHR_incremental_present` is about windows, which Venus
does itself. When a program asks for it, Venus asks the Mac's side for it too.
Where the driver there has no windows, as ours, starting the GPU fails.

**Our fix.** linoxs-gpu leaves it out (`vkCreateDevice` in `gpu/vulkan.c`).

## 19. KosmicKrisp ends the program for some linear pictures

**Project:** Mesa's KosmicKrisp, 26.3.2. **Found:** 20 Dec 2026, with Zink.
**Confirmed upstream:** no; seen only through linoxs-gpu.

**What goes wrong.** For a picture with rows one after another (linear) that may
also be read as "input attachment", it asks Metal for a kind of texture that
Metal does not have in that form. Metal then ends the whole process.

**Our fix.** linoxs-gpu drops that use for linear pictures (`change_image`).
Programs that read in a shader what is already in their window would see wrong
colours; none was met.

## 20. A click as a menu closes ends all X11 programs

**Project:** xwayland-satellite, 0.8.3 and before, `src/server/event.rs`.
**Found:** 20 Dec 2026, with GPeriodic (GTK 2) and Alpine's package. **Confirmed
upstream:** the abort was seen with Alpine's unchanged build; in 0.8.3 the same
code is there by reading.

**What goes wrong.** xwayland-satellite stands between X11 programs and the
window system. If the mouse button goes down in the moment in which a menu
closes, it looks for the window under the pointer, finds none, and ends itself
with an error. Every X11 program that it serves ends too.

**Why it matters.** Unsaved work is lost. It needs a fast hand: in our tests it
came in 2 of some 35 tries made for it.

**Our fix.** We build it ourselves with a small patch
(`tools/guest/xwayland-satellite.patch`): such a click is left out.

**How to see it.** `window-test.py` clicks this way. With `LINOXS_X11_LOG=1` the
patched version says "could not click on surface: stale surface".

## 21. A Java dialog sometimes gets no keyboard

**Project:** xwayland-satellite, 0.8.3, `src/server/event.rs`. **Found:** 20 Dec
2026, with a small Swing program. **Confirmed upstream:** the log of Fedora's
code, with only our patch for 20, shows that the message below is never sent.

**What goes wrong.** Some X11 programs ask to be told, with a message, when a
window gets the keyboard. xwayland-satellite looks up whether a window has asked,
but looks in the record of the keyboard instead of the window's. So the answer is
always no. The window does have the keyboard then, but Java does not always
notice, and ignores all keys until one clicks.

**Why it matters.** It looks as if the program hangs. It is a matter of timing: 2
of 48 dialogs in our test.

**Our fix.** The second part of `tools/guest/xwayland-satellite.patch` looks in
the right place, and sends the message after giving the keyboard as before. Then
none of 156 dialogs was without keyboard.

**How to see it.** `window-test.py` closes such a dialog with Return. With
`-e LINOXS_X11_LOG=1 -e RUST_LOG=xwayland_satellite=debug`, the old version says
"focusing (take_focus=false)" for a Java window.

---

## 22. UML can forget an interrupt that comes together with another

**Project:** Linux kernel, UML port, `arch/um/kernel/irq.c` and
`arch/um/os-Linux/irq.c`. **Found:** 20 Dec 2026: a published port stopped
answering, in one of two runs of all our tests at once. **Confirmed upstream:**
no. The code has the same pattern, but it was not tested on stock UML.

**What goes wrong.** When something arrives from outside (network data, a disk's
answer), UML asks the host for a list of what is ready, up to 64 entries, and
deals with one after the other. The list is always in the same place in memory.
While UML deals with an entry, it can be interrupted by the next arrival. Then it
fetches a new list into that same place, and deals with that. Back at the first
list, the entries that it had not come to yet have been overwritten. Each arrival
is announced only once, so these are lost.

**Why it matters.** What waits for such an entry can wait for ever. In our case
the Mac had 128 connections for a web server in the machine, and the part of the
kernel that takes them in was never told.

**Our fix.** The host gives one entry at a time (`host/os-darwin/irq.c`), and the
kernel notes all it needs of it before it deals with it (our kernel branch).

**How to see it.** Rare: a counter built in for the purpose found two such
interruptions in three busy runs, without harm, and in a run of all tests one
that overwrote an entry. In the machine that had stopped, `lsof` showed one
announcement waiting in the queue for published ports, while `/proc/interrupts`
no longer counted any for `hostport`.

---

## 23. QEMU's user mode passes 4 KiB `madvise` calls to a 16 KiB host

**Project:** QEMU 10.0 (Debian 13's `1:10.0.13+ds-0+deb13u1`),
`linux-user/mmap.c`, `target_madvise`. **Found:** 22 Dec 2026, running
`node` from an amd64 image (plan R.9). **Confirmed upstream:** in Debian's
unchanged QEMU, not in QEMU's own release.

**What goes wrong.** An x86-64 program works in 4 KiB pages; the Mac's, and so
linoxs's, are 16 KiB. When a program says it no longer needs some memory
(`madvise(MADV_DONTNEED)`), QEMU hands the call straight to the kernel if the
memory is ordinary memory. A 4 KiB range that does not start on a 16 KiB
boundary is not a valid range for the kernel, which answers "invalid argument".

**Why it matters.** Node.js (V8) gives up on that answer: every `node` from an
amd64 image ended at once with "Check failed: 0 == ret".

**Our fix.** linoxs builds its own QEMU (`tools/guest/qemu.sh`) with
`tools/guest/qemu-madvise.patch`: QEMU passes on only the whole 16 KiB pages in
the range and empties the 4 KiB pages at either edge itself, as the call would
have.

**How to see it.** `linoxs run --platform linux/amd64 node:22-slim node -e 1`
with Debian's own `qemu-x86_64`.

---

## 24. arm64 UML port: signal frames lack the fault's syndrome

**Project:** the third-party arm64 UML port, `arch/arm64/um/signal.c`.
**Found:** 22 Dec 2026, with Node 22 and `javac` under amd64 emulation (plan
R.9). **Confirmed upstream:** the port's code has no such record; not run there.

**What goes wrong.** When arm64 Linux sends a program a signal for a memory
fault, the signal's frame says what the fault was (the "ESR": among other
things, whether it was a write). The port left that record out.

**Why it matters.** QEMU's user mode protects pages it has translated code
from, and when a write to one of them faults, it lets the write through after
noting the change. It reads that record to know the fault was a write; without
it, it guesses from the instruction, and it takes an atomic one (`CASAL`) for a
read. The program then got the fault as a crash: Node 22 at every exit, and
`javac`.

**Our fix.** The frame of a `SIGSEGV` or `SIGBUS` carries the record, as on
arm64 Linux (our kernel branch, `um: arm64: an esr_context in fault signal
frames`).

**How to see it.** `linoxs run --platform linux/amd64 node:22-alpine node -e 1`
with the kernel before that commit: it prints, then ends with a segmentation
fault.

---

## 25. QEMU's user mode writes into a page past the end of a file

**Project:** QEMU 10.0, `linux-user/mmap.c`, `mmap_frag`. **Found:** 22 Dec
2026, starting systemd from an amd64 image. **Confirmed upstream:** QEMU's own
comment describes it ("Here be dragons", with a FIXME); seen with Debian's QEMU.

**What goes wrong.** When a mapping covers only part of a host page, QEMU fills
its part of that page itself, by reading the file into it. If the host page is
still mapped from a file and lies past that file's end, the read cannot write
there, and the mapping fails with "Bad address".

**Why it matters.** On a 4 KiB host this needs an unusual library; on 16 KiB
pages any library whose data starts at another offset modulo 16 KiB than in the
file does it. systemd 252 could not load `libaudit.so.1` ("failed to map segment
from shared object"), so it could not start.

**Our fix.** `tools/guest/qemu-frag.patch`: when the read reports "Bad address",
QEMU makes that host page ordinary memory, keeps what its other pages held, and
reads again.

**How to see it.** `linoxs run --platform linux/amd64 jrei/systemd-debian:12
/usr/lib/systemd/systemd --version` without the patch.

---

## 26. QEMU's user mode refuses a fork into new namespaces

**Project:** QEMU 10.0, `linux-user/syscall.c`, `do_fork`. **Found:** 22 Dec 2026,
with systemd in an amd64 environment. **Confirmed upstream:** a deliberate
limit, written in QEMU's source.

**What goes wrong.** `clone` without shared memory but with `CLONE_NEWNS`,
`CLONE_NEWNET`, `CLONE_NEWPID` and the like (a fork whose child gets its own
mounts, network or process numbers) is answered "invalid argument".

**Why it matters.** systemd starts services that way when they have their own
`/tmp`, network or credentials. Two of systemd's own units failed at every
start, and any unit with such settings failed.

**Our fix.** `tools/guest/qemu-clone-ns.patch`: QEMU forks, and the child makes
the namespaces with `unshare`; a new PID namespace the parent makes before the
fork and then leaves again. A failure is still reported as the clone's.
User namespaces (`PrivateUsers=`, `unshare -U`) still fail: Linux makes them only
for a process with one thread, and QEMU always has a second one.

**How to see it.** In an amd64 systemd environment without the patch:
`systemctl --failed` lists `systemd-tmpfiles-setup.service`.

---

## 27. QEMU's user mode receives nothing when there is no data buffer

**Project:** QEMU 10.0, `linux-user/syscall.c`, `do_sendrecvmsg_locked`.
**Found:** 22 Dec 2026, with systemd's `PrivateNetwork=` under amd64 emulation.
**Confirmed upstream:** in QEMU's source: sending without a buffer was allowed
by an earlier change, receiving was not.

**What goes wrong.** `recvmsg` with no data buffer, only room for a control
message (how a program takes a descriptor another one sent), returns 0 at once
without asking the kernel: no descriptor, and no "nothing there yet".

**Why it matters.** systemd keeps a service's network namespace in a socket in
just that way, and took the 0 for an error: every service with
`PrivateNetwork=yes` failed ("Input/output error").

**Our fix.** `tools/guest/qemu-recvmsg.patch`: such a call goes to the kernel.

**How to see it.** `systemd-run --wait -p PrivateNetwork=yes true` in an amd64
systemd environment without the patch: exit status 225.

---

## 29. KosmicKrisp counts no primitives without transform feedback

**Project:** Mesa, KosmicKrisp with merge request !44928 (not yet merged or
released). **Found:** 25 Dec 2026. **Confirmed upstream:** the driver as built
from that commit offers neither `primitivesGeneratedQuery` nor
`pipelineStatisticsQuery`.

**What goes wrong.** Zink's `GL_PRIMITIVES_GENERATED` gives 0, with no error,
unless transform feedback is running.

**Our fix.** None. Few programs ask that way.

**How to see it.** `tools/gpu/gl3.c`, the line "generated without feedback".

## Ours, not upstream

These bugs were in linoxs's own code:
- the CPU's features weren't reported to programs (AT_HWCAP 0);
- programs couldn't read the CPU timer;
- `/dev/pts` and `/dev/shm` were missing;
- a program's additions to a file in a shared Mac folder could be lost, if the
  file was watched and another program looked at it at that moment: an old
  size from the Mac replaced the new one (14 of 32 files in a test made for
  it, 0 of 96 since; only in commit `078594f` to `ded20de`,
  `hostfs_refresh`);
- when the Mac is busy, macOS sometimes drops reports of changed files, and says
  so. linoxs only wrote that into the kernel's log, so programs in Linux never
  heard of those changes (up to 1,400 of 2,000 files in our test). Now linoxs
  looks through the folder itself and reports what is new or changed. Deleted
  files cannot be found that way: for these, programs get Linux's own notice that
  some reports were lost (`IN_Q_OVERFLOW`).

The first three are described in `docs/m5-16k-compat.md` and `docs/m5-ltp.md`.

---

## 21. Stopping a virtual CPU is not safe in a signal handler either

**Project:** macOS, Hypervisor.framework (26.7.3, build 25G342), `hv_vcpus_exit`.
**Found:** 21 Dec 2026, with the system call queue spike (plan P.8).
**Confirmed upstream:** seen under the debugger in linoxs, not in a small
program by itself.

**What goes wrong.** `hv_vcpus_exit` makes a virtual CPU stop and return to
its thread. Apple says it may be called from any thread. Inside, it takes a
lock. If a signal arrives while one thread holds that lock, and the signal's
handler calls `hv_vcpus_exit` too, macOS ends the whole process
("Trying to recursively lock an os_unfair_lock"). It is the same kind of
problem as number 13.

**Why it matters.** linoxs's interrupt handlers call it to bring a running
Linux program back to the kernel. Until now nothing else called it outside a
handler, except, rarely, the kernel waking a CPU (`os_alarm_process`). The
spike calls it often from ordinary code, and Linux and all programs were gone
without a message in most runs of a test on 4 CPUs (exit status 137).

**What we do.** Every call blocks all signals around it (`vcpu_exit` in
`host/os-darwin/vm.c`). After that: 9 of 9 runs of the same test passed, and a
normal system call is no slower (760 ns, as before).

**To see it:** `tools/syscalls/qsc.c stress` with `LINOXS_QUEUE=1` and 4 CPUs,
on linoxs before the commit that adds this entry.

## 28. Mesa uploads integer textures with a shader for floats

**Project:** Mesa, the upload of textures from buffers (`st_pbo`), 25.0.7. **Found:**
23 Dec 2026, with Firefox. **Confirmed upstream:** seen in the shader that Debian's
unchanged Mesa makes (`ZINK_DEBUG=spirv`); newer versions were not looked at.

**What goes wrong.** Mesa fills a texture from a buffer by drawing, with a small
shader of its own. Its outputs are declared as floats also when the texture holds
integers. Vulkan leaves open what then happens. Most GPUs pass the bits on. On
Metal nothing is drawn, and the texture stays zero.

**Why it matters.** Firefox keeps the description of all it draws in such a texture:
text, icons and pages were white.

**Our fix.** linoxs-gpu gives such a shader outputs of integers (`gpu/spirv.c`).

**How to see it.** `tools/gpu/ints.c`, which `gpu-test.sh` runs: "buffer" is 0
without the fix.

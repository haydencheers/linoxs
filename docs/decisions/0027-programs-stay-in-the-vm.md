# 0027: Linux programs stay in the VM, not as macOS processes

Status: **decided, 24 Dec 2026** (owner: "I understand why we need to keep this
design"). Nothing changes; this records why, so that it need not be worked out
again.

## The idea

The Linux kernel is a macOS process already. Its programs could be too: each
Linux process a macOS process of its own, without a VM, with its `svc`
instructions rewritten as the code is loaded so that they reach our kernel.
They would show in Activity Monitor one by one, and there would be no VM exit
of about 720 ns in each system call.

## Why not

A Linux program assumes things of the processor that macOS keeps for itself.

| What | On macOS | |
|---|---|---|
| A system call that was not rewritten | goes to macOS, which reads the call's number from x16, where Linux has it in x8. A Linux `svc #0` with 20 in x16 was answered as macOS's `getpid`. So a missed call is some call of macOS, not an error, and rewriting would have to miss nothing, code made at run time included | tested |
| `TPIDR_EL0`, where Linux programs find each thread's data | overwritten by macOS: 842 of 2,000 checks | tested, by liberoxs, 21 Dec 2026 |
| x18, which Linux programs may use | cleared by macOS: 1,124 of 2,000 checks | tested, by liberoxs, 21 Dec 2026 |
| 0x400000, where programs that are not position-independent must be | refused: `mmap` with `MAP_FIXED` gives ENOMEM | tested |

The registers weigh most: every use of them, in every program and library,
would have to be found and rewritten, and one that is missed is a crash or
wrong data at some later time. In the VM all of this is as Linux expects.

**Nor would it be faster.** The kernel would be in another process, and a
request to one that waits, and back, took 5.1 to 5.2 µs through pipes and 3.4
to 6.7 µs through shared memory with a sleep and a wake, against about 0.7 µs
for leaving the VM and returning. (100,000 requests, two runs of three rounds; the Mac was
busy, load 11 to 12, so quiet figures may be lower.) Without sleeping it is 73
ns, but takes a second busy core ([syscall-queue.md](../syscall-queue.md)).

**The kernel inside each program's process** would save that way, as Microsoft's
LiteBox does on Linux. Then a program can overwrite the kernel, and all the
processes would have to share one kernel's state; LiteBox has no `fork` yet
(read in its source, version 0.2.0, 24 Dec 2026).

**Rewriting `svc` but keeping the VM** is possible: instructions are all four
bytes, our kernel sees each file as it is loaded, and a call that is missed
still traps, so it is slower and not wrong. It gains nothing by itself, as the
call must still leave the VM; it would only feed the queue of plan P.8, which
made Redis and nginx slower and is closed.

## What the VM gives

- **Limits.** An environment's CPUs and memory are its machine's (`--cpus`,
  `-m`). macOS has no simple way to put one limit on a group of ordinary
  processes.
- **Isolation.** Each environment has a kernel of its own: one that crashes
  does not take the others with it. Programs see only the Mac folders they
  were given. No person has reviewed the code, so this is not a promise about
  programs that mean harm.
- **A clean end.** Stopping an environment ends all that runs in it.

## What there is of the idea

- `linoxs apps NAME`: programs with windows as Mac apps, with their own icon,
  Dock entry and menus, also in Spotlight
  ([0013](0013-windows.md)).
- The Mac app's Programs list and `linoxs ps --in NAME`: what runs in an
  environment, and its memory.

`spikes/native-process/probe.c` is the test of 24 Dec 2026 (Apple M4 Pro,
macOS 26.7.3). The two registers: liberoxs's `tests/tpidr-kept.c` and
`tests/x18-kept.c`.

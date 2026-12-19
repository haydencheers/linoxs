# A shared queue for system calls

Plan P.6, an experiment in stages. The idea is FlexSC's (Soares and Stumm,
OSDI 2010): a program leaves its request in memory shared with the kernel, and
a kernel thread on another CPU answers it, so that the program need not leave
the VM.

## (a) What passing a request costs

M4 Pro, macOS 26.7.3, 19 Dec 2026. `tools/queue-bench.py`: median of 10 rounds
of 1 to 3 million each (background: 0.5 million), all kinds in turn, nothing
else running. The prototype `spikes/hvf-trap`, without Linux.

| | ns | lowest to highest |
|---|---:|---:|
| Request and answer, program in the VM, Mac thread on another core | 73 | 72 to 75 |
| The same between two threads of the Mac | 73 | 72 to 75 |
| The same from the VM, the answering thread at background priority | 287 | 280 to 296 |
| Leaving the VM and coming back, nothing else | 628 | 625 to 630 |
| A system call that leaves the VM, all registers saved | 674 | 672 to 676 |

The request is six arguments and a number in one 128-byte line, the answer is
in another; both sides wait in a loop.

So the way there and back is about 9 times shorter, and the VM adds nothing to
it. **Stage (b) is worth doing.** What this does not show:
- the answering core is busy all the time, also when nothing is asked. A
  thread that sleeps instead must be woken, which takes macOS microseconds;
- the kernel's own work for the call is not included, nor is making the
  kernel's thread act for the program (its files, memory and credentials);
- a program that waits for the answer uses two cores for the work of one;
- macOS decides which core a thread gets. At background priority, where it
  normally uses the efficiency cores, the gain falls to about 2.3 times.

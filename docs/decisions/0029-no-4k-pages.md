# 0029: No 4 KiB pages and no FEX; amd64 stays on QEMU

Status: decided by the owner, 24 Dec 2026. Nothing was built.

## Decision

linoxs keeps 16 KiB pages and does not adopt FEX. It builds no 4 KiB kernel,
neither for every machine nor for amd64 machines only. x86-64 images keep
running under QEMU's user mode ([0022](0022-amd64.md)).

x86-64 support is for compatibility only, and arm64 is the future: it is not
worth a second kernel, or changes to the kernel's memory management, to make
emulation faster.

## Why it came up

FEX runs x86-64 programs faster than QEMU but needs 4 KiB pages
([the earlier spike](../r4-fex.md)). liberoxs, another of the owner's
projects, gives its programs 4 KiB pages with one kernel, so the question was
whether linoxs could. The bar: if 4 KiB pages would noticeably slow ordinary
arm64 work, do not do it.

It cannot in the same way. A Linux kernel's page size is fixed when it is
built, so there is either one 4 KiB kernel for everything or a second kernel.

## What was found (Apple M4 Pro, macOS 26.7.3)

**Program memory** already uses 4 KiB hardware page tables, which the host
builds from the kernel's. The kernel reaches user memory through its linear
map, so that needs no change either.

**What would have to change:**

- `vmalloc`, the per-CPU allocator and some `vmap` users (`io_uring`, BPF ring
  buffers, GPU buffers) map single pages as host `mmap`s, which are 16 KiB.
  This cannot be fixed in the architecture code alone; a rough estimate is 150
  to 300 lines of generic kernel code.
- The window server maps program memory into a Mac process
  (`window/server.m`); with scattered 4 KiB pages it would have to copy.
- `gpu/device.c` places GPU memory in units of 16 KiB.

**Speed.** Page faults, counted on linoxs (16 KiB) and on Apple's `container`
(4 KiB, huge pages off). The extra time is calculated at about 1.4 us a fault
on linoxs, not measured, and leaves out other costs.

| Workload | Faults, 16 KiB to 4 KiB | Estimated extra time |
|---|---|---|
| Compile, 4 C++ files | 60.7k to 236.8k | 4% |
| `python -c pass` | 562 to 1,221 | 12% |
| Python imports | 1,493 to 4,365 | 8% |
| Python, 1 million objects | 17.8k to 70k | 25% |
| Postgres, 20,000 transactions | 22k to 30k | 1% |
| Postgres, 500 new connections | 241k to 513k | 15 to 60% |

So one 4 KiB kernel for everything fails the bar. A second kernel for amd64
machines only would pass it, and was turned down for the reason above.

**Memory ordering** would not have been in the way. A VM can have the chip's
TSO mode (`ACTLR_EL1.EnTSO`, macOS 15 and later). A message-passing test on two
virtual CPUs saw over 100 million out-of-order reads in each run with it off,
and none with it on. FEX itself was not run: it does not start on 16 KiB
pages.

## When to look again

Only if x86-64 stops being a matter of compatibility alone: for instance, if
something the owner needs has no arm64 version and is too slow under QEMU.

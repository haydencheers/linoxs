# 0011: one file cache for the Mac and the guest

**Status:** prototype done, 19 Dec 2026 (plan B.1b). Not built into linoxs;
the decision to do so is open.

Today a file that a guest reads is in memory twice: in macOS's file cache, and
in the guest's, which counts as linoxs-vm's memory. The question is whether
guest programs can use macOS's cached pages themselves.

## The prototype

`spikes/hvf-trap --file FILE [--keep]`: maps a file of the Mac, gives that
mapping to the VM, and a program in the VM reads it. No Linux is involved.
M4 Pro, macOS 26.7.3, a file of 512 MB:

| Question | Answer |
|---|---|
| Does `hv_vm_map` take a file's mapping? | yes, read-only; writing was not tried |
| Are the contents right? | yes, all of them |
| Is a change made with `write()` on the Mac seen? | yes, by the next read |
| Memory that counts as the process's | 3 MB before, 3 MB after reading all of it |
| The Mac cuts the file short | the VM stops with the address; the process lives. Linux can turn that into SIGBUS |

| Speed, GB/s, file in macOS's cache | median of 7 | lowest to highest |
|---|---:|---:|
| The VM reads it, first time | 9.2 | 0.7 to 9.5 |
| second time | 7.3 | 0.5 to 8.8 |
| third time | 52 | 2.3 to 57 |
| `read()` into a buffer on the Mac, and the same sum | 14 | 7.1 to 15 |

Asking macOS for the pages beforehand (`MADV_WILLNEED`, or touching each) did
not make the first time faster. Files written a moment before are slow too
(0.4 to 1 GB/s at first).

**These speeds are to be measured again after a restart of the Mac.** It had 5%
of its memory free, because 22 GB were wired for a reason not found
(`docs/performance.md`). The very slow runs are probably macOS taking pages
back; that was not checked.

So pages can be shared and can be taken back by macOS. The first use of each
page costs about 1.8 us; reading once and never again is slower than `read()`.

## Images

Their files are inside an ext4 disk, and only whole 16 KiB pages that start at
a multiple of 16 KiB can be shared. `tools/image-layout.py`:

| Image | file data | in one piece | usable as they lie |
|---|---:|---:|---:|
| debian:13 | 142 MB | 100% | 30% |
| nginx | 181 MB | 100% | 29% |
| node:22 | 1,126 MB | 100% | 46% |
| postgres:17 | 491 MB | 100% | 52% |

Files are never scattered; they only start at the wrong place.

## What is left to find out

- How Linux gives such pages to programs. They are not part of its memory
  (no `struct page`), which is what its DAX support is for.
- Writing, and shared writable mappings.
- The gain for real programs, against today's shared folders and images.

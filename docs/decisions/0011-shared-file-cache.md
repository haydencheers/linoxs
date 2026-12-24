# 0011: one file cache for the Mac and the guest

**Status:** prototype done, 19 Dec 2026 (plan B.1b). Not built into linoxs;
the decision to do so is open.

**24 Dec 2026: measured again, and not to be built as things stand** (the
last section). Whether to close it is the owner's decision.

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
| The VM reads it, first time | 9.5 | 7.2 to 9.6 |
| second time | 9.7 | 9.5 to 57 |
| third time | 58 | 57 to 59 |
| `read()` into a buffer on the Mac, and the same sum | 17 | 17 to 17 |

Asking macOS for the pages beforehand (`MADV_WILLNEED`, or touching each) did
not make the first time faster. Measured with 28% of the Mac's memory free.
With 5% free, earlier that day, some runs were more than ten times slower
(down to 0.4 GB/s).

So pages can be shared and can be taken back by macOS. The first use of each
page costs about 1.7 us; reading once and never again is slower than `read()`.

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

### Aligned images

ext4 can hand out space in pieces of 16 KiB (its `bigalloc` option with
`cluster_size = 16384`). Every file then starts at a multiple of 16 KiB. The
same layers, unpacked both ways, once each:

| Image | usable, now | usable, aligned | on the Mac, now | aligned | unpacking |
|---|---:|---:|---:|---:|---:|
| debian:13 | 28% | 100% | 162 MB | 216 MB (+33%) | 0.7 to 0.9 s |
| nginx | 27% | 100% | 201 MB | 251 MB (+25%) | 0.8 to 0.9 s |
| node:22 | 47% | 100% | 1,224 MB | 1,534 MB (+25%) | 3.3 to 3.7 s |
| postgres:17 | 55% | 100% | 525 MB | 626 MB (+19%) | 1.6 to 1.8 s |

Environments work on such images: e2fsck finds nothing wrong after growing the
disk from 16 to 64 GB and adding the journal (three images), nor after the VM
was killed while it wrote (3,902 saved files right), nor after PostgreSQL's
pgbench. The times were taken while the Mac was short of memory.

**Not switched on:** it costs space, and gains nothing until Linux can use the
shared pages. It needs only a `/etc/mke2fs.conf` in the unpack root, or
`-O bigalloc -C 16384` for mke2fs; images already unpacked must be unpacked
again.

## What is left to find out

- How Linux gives such pages to programs. They are not part of its memory
  (no `struct page`), which is what its DAX support is for.
  In 7.2 DAX needs ZONE_DEVICE, and that memory hotplug (with removal) and
  SPARSEMEM_VMEMMAP; UML has none of them. That is the main work.
- Writing, and shared writable mappings.
- The gain for real programs, against today's shared folders and images.

## Measured on 24 Dec 2026: what there is to gain

M4 Pro, macOS 26.7.3.

**Between machines: nothing for environments.** After reading all of a 512 MB
file, 100% of it was in macOS's memory and 0% of its `clonefile()` clone
(`mincore`). Every environment and named container has its own clone of its
image's disk, so they could never share pages. Only throwaway runs of one image
open the same file.

**In one machine: little.** What would stay duplicated under pressure is mostly
the file pages that programs have mapped. 90 s after start:

| Container | `Mapped` | Footprint of its `linoxs-vm` |
|---|---:|---:|
| `debian:13`, idle | 2 MB | |
| `nginx:alpine` | 5 MB | |
| `node:22`, an HTTP server | 35 MB | |
| `postgres:17`, after `pgbench` | 155 MB, of which 140 MB shared memory | |

Footprints of the four were 66, 89, 121 and 755 MB (not matched to the rows).
The free-page giveback and the dropping of unused cache already return the rest
(`docs/performance.md`). Desktops were not measured.

**Execution is not what stands in the way.** A VM runs code from a mapping of a
file, up to 16 GB, when the file is opened read-write, mapped `PROT_READ`, and
given to the VM as read and execute. macOS refuses `PROT_EXEC` on the Mac side,
which is not needed.

**What DAX would need** (read in the source): `ZONE_DEVICE`, and so sparse
memory and hot-plug, which User-mode Linux has not; and ext4 allows DAX only
with 16 KiB blocks, so the bigalloc images above would not do.

One small thing came out of it: a machine that uses over 1% of a CPU never
counts as idle, so it keeps its file cache until macOS is short of memory.
Trimming the cache now and then in `giveback.c` would cover that. Not built.

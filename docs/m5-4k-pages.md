# M5 spike: 4 KiB guest pages on a 16 KiB host

Date: 18 Dec 2026. Status: spike stopped at a known wall; design below is
a proposal, nothing past the first two steps is built, and it will not be
([decision 0029](decisions/0029-no-4k-pages.md), 24 Dec 2026).

## Why it matters

Most Linux arm64 binaries assume 4 KiB pages (Alpine/musl ones often have
4 KiB-aligned segments); linoxs runs 16 KiB guest pages (DESIGN risk 3).
Under the HVF backend, **user** memory no longer depends on the host page
size: processes are mapped by our own stage-1 tables, which use a 4 KiB
granule. What is left is the **kernel's own** mappings, which are still
host `mmap`s in the linoxs process.

## How to reproduce

    VARIANT=-4k tools/uml-build/linoxs-kernel.sh      # build/uml-linoxs-4k/
    LINOXS_KERNEL=build/uml-linoxs-4k/linux.elf LINOXS_TRACE_MAP=1 \
        build/host/linoxs run --no-net build/m4/bin/hello

`tools/uml-build/linoxs-4k.config` is the variant. `LINOXS_TRACE_MAP=1`
makes the host print refused `os_map_memory` calls and every
`os_protect_memory`. SIGINFO (^T) prints the kernel's printk buffer, which
is how the early panics below were read (`host/os-darwin/klog.c`).

## What the spike found, in order

1. **Loader: W+X pages.** With 4 KiB `ALIGN(PAGE_SIZE)` in the linker
   script, executable and writable sections share 16 KiB host pages and the
   loader (rightly) refuses. Fixed for all linoxs builds: `SEG_ALIGN`
   (16 KiB) at the three text boundaries (`arch/um/kernel/dyn.lds.S`,
   `arch/um/include/asm/common.lds.S`); no change to the 16 KiB build.
2. **Signal stack too small.** UML uses a kernel stack (THREAD_SIZE) as the
   signal stack; 4 x 4 KiB is below Darwin's MINSIGSTKSZ (32 KiB):
   `sigaltstack` ENOMEM. Variant sets `CONFIG_KERNEL_STACK_ORDER=4` (64 KiB,
   as in the 16 KiB build).
3. **vmalloc'd thread stacks** (`CONFIG_VMAP_STACK`): the kernel maps each
   4 KiB page of the vmalloc area with its own host `mmap`; on a 16 KiB
   host that is EINVAL. Variant turns VMAP_STACK off.
4. **Any vmalloc**: the next vmalloc user fails the same way
   (`os_map_memory(0xf020800000, off 0xe3a000, len 0x1000)`). **This is
   the wall.**

## Proposed design (not built)

The kernel-side mappings that remain are the vmalloc area (vmalloc,
vmap), and in principle the fixmap. The direct map of physmem is one big
mapping made at boot and is fine.

- **vmalloc at host-page granularity.** On UML-linoxs with
  PAGE_SIZE < 16 KiB, back every vmalloc area with order-2 (16 KiB,
  physically contiguous, 16 KiB-aligned) allocations at 16 KiB-aligned
  addresses, rounding sizes up. Linux already has the shape of this for
  huge vmap: `arch_vmap_pte_supported_shift()` (arm64 uses it for
  contiguous PTEs) chooses the page order for areas created with
  `VM_ALLOW_HUGE_VMAP`. The change would make that the default for every
  vmalloc on this configuration.
- **kern_map coalescing.** `arch/um/kernel/tlb.c` maps kernel PTEs one
  page at a time. For init_mm, gather the four PTEs of each 16 KiB host
  page and issue one host mapping when they are consecutive in physmem and
  agree on protection; refuse (WARN) otherwise.
- **vmap of arbitrary pages** (`vmap()` of a page array that is not
  16 KiB-contiguous) cannot be expressed. Audit the users in our config;
  the hope is that UML's few drivers do not need it.
- Cost: up to 12 KiB waste per small vmalloc; order-2 allocations can
  fail under fragmentation.

The alternative, running kernel code inside the VM too, is a different
architecture (not UML) and is out of scope.

## Decision needed

Whether 4 KiB guest pages are worth a vmalloc change of this size, or
whether M5 should first measure how many real binaries fail on 16 KiB
pages (Debian 13's and Go's run today).

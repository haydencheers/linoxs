// SPDX-License-Identifier: GPL-2.0
/*
 * Loads the kernel image (decision 0003): a static-pie aarch64 ELF, based
 * at vaddr 0, with only R_AARCH64_RELATIVE relocations (some in text).
 *
 * Layout (decision 0004, addendum 2). One address range is reserved,
 * PROT_NONE, ending at LINOXS_TOP:
 *
 *   base                   image_end                                top
 *   | kernel image (= start | physmem from the shm file, VMALLOC_OFFSET, |
 *   | of UML "physmem")     | vmalloc, argv page ...                     |
 *
 * UML puts physical memory at the kernel's own load address
 * (uml_physmem = __binary_start), then vmalloc above it, all inside what the
 * host gave it. The kernel maps those itself with MAP_FIXED; the loader only
 * makes sure the whole range is ours.
 *
 * Where the range goes is dictated by UML's layout rules:
 *
 *  - TASK_SIZE is the top address minus the stub pages, rounded down to
 *    UML's top page-table granule (512 GiB here);
 *  - the fixmap sits just below TASK_SIZE and vmalloc runs from above
 *    physmem up to the fixmap, so the image, physmem and every vmalloc
 *    address must lie below TASK_SIZE, and all of it must be ours.
 *
 * So the range is [LINOXS_TASK_SIZE - reserve, LINOXS_TASK_SIZE + 1 GiB):
 * the top is 1 GiB above a 512 GiB boundary (TASK_SIZE comes out as that
 * boundary), and everything the kernel maps below TASK_SIZE is inside the
 * reservation. TASK_SIZE is also how much address space a guest program
 * gets. Programs expect about 128 TiB (47 bits): tcmalloc, as in MongoDB,
 * places its heap by hints all over that range and aborts under a 1 TiB
 * limit. So the range is at the last 512 GiB boundary of a macOS arm64
 * process (its addresses end at 0x7ffffe000000), where nothing else is.
 *
 * Guest user addresses (0..TASK_SIZE) never live in this process: under
 * UML they were other host processes, under linoxs they are the HVF VM.
 */
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "internal.h"

struct linoxs_image linoxs_image;

#define LINOXS_TASK_SIZE	(255UL << 39)	/* 127.5 TiB */
#define LINOXS_ABOVE	(1UL << 30)
#define KPAGE		16384UL

typedef struct {
	unsigned char e_ident[16];
	uint16_t e_type, e_machine;
	uint32_t e_version;
	uint64_t e_entry, e_phoff, e_shoff;
	uint32_t e_flags;
	uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;
typedef struct {
	uint32_t p_type, p_flags;
	uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;
typedef struct { int64_t d_tag; uint64_t d_val; } Elf64_Dyn;
typedef struct { uint64_t r_offset, r_info; int64_t r_addend; } Elf64_Rela;
enum { PT_LOAD = 1, PT_DYNAMIC = 2, PF_X = 1, PF_W = 2, PF_R = 4,
       ET_DYN = 3, EM_AARCH64 = 183, DT_NULL = 0, DT_RELA = 7, DT_RELASZ = 8,
       DT_RELR = 36, R_AARCH64_RELATIVE = 1027 };

#define FAIL(...) do { snprintf(err, errlen, __VA_ARGS__); goto out; } while (0)

static uint64_t round_up(uint64_t x, uint64_t a)
{
	return (x + a - 1) & ~(a - 1);
}

int linoxs_load_kernel(const char *path, unsigned long reserve,
		       struct linoxs_image *out, char *err, int errlen)
{
	unsigned char *file = MAP_FAILED, *base = MAP_FAILED;
	struct stat st;
	int fd, ret = -1;
	uint64_t span = 0;
	unsigned long nrel = 0;

	if ((long)getpagesize() != (long)KPAGE) {
		snprintf(err, errlen, "host page size %d, kernel built for %lu",
			 getpagesize(), KPAGE);
		return -1;
	}
	fd = open(path, O_RDONLY);
	if (fd < 0 || fstat(fd, &st) < 0)
		FAIL("open %s: %s", path, strerror(errno));
	file = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (file == MAP_FAILED)
		FAIL("mmap %s: %s", path, strerror(errno));

	Elf64_Ehdr *eh = (Elf64_Ehdr *)file;
	if (st.st_size < (off_t)sizeof(*eh) || memcmp(eh->e_ident, "\177ELF", 4) ||
	    eh->e_ident[4] != 2 || eh->e_type != ET_DYN ||
	    eh->e_machine != EM_AARCH64)
		FAIL("%s: not a 64-bit aarch64 static-pie ELF", path);
	Elf64_Phdr *ph = (Elf64_Phdr *)(file + eh->e_phoff);
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > span)
			span = ph[i].p_vaddr + ph[i].p_memsz;
	span = round_up(span, KPAGE);
	reserve = round_up(reserve, KPAGE);
	if (span == 0 || span + (64UL << 20) > reserve)
		FAIL("image of %llu bytes does not fit a %lu-byte reservation",
		     (unsigned long long)span, reserve);

	/* The whole range, inaccessible until something maps into it. */
	void *want = (void *)(LINOXS_TASK_SIZE - reserve);
	base = mmap(want, reserve + LINOXS_ABOVE, PROT_NONE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (base == MAP_FAILED)
		FAIL("reserving %lu bytes: %s", reserve, strerror(errno));
	if ((void *)base != want)
		FAIL("could not reserve at %p (got %p)", want, (void *)base);

	if (mmap(base, span, PROT_READ | PROT_WRITE,
		 MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == MAP_FAILED)
		FAIL("mapping the image: %s", strerror(errno));
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		if (ph[i].p_offset + ph[i].p_filesz > (uint64_t)st.st_size)
			FAIL("segment %d runs past the end of the file", i);
		memcpy(base + ph[i].p_vaddr, file + ph[i].p_offset,
		       ph[i].p_filesz);
	}

	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_DYNAMIC)
			continue;
		uint64_t rela = 0, relasz = 0;
		for (Elf64_Dyn *d = (Elf64_Dyn *)(base + ph[i].p_vaddr);
		     d->d_tag != DT_NULL; d++) {
			if (d->d_tag == DT_RELA)
				rela = d->d_val;
			else if (d->d_tag == DT_RELASZ)
				relasz = d->d_val;
			else if (d->d_tag == DT_RELR)
				FAIL("DT_RELR relocations are not supported");
		}
		for (Elf64_Rela *r = (Elf64_Rela *)(base + rela);
		     (unsigned char *)r < base + rela + relasz; r++) {
			if ((uint32_t)r->r_info != R_AARCH64_RELATIVE)
				FAIL("unsupported relocation type %u",
				     (uint32_t)r->r_info);
			if (r->r_offset + 8 > span)
				FAIL("relocation outside the image");
			*(uint64_t *)(base + r->r_offset) =
				(uint64_t)base + r->r_addend;
			nrel++;
		}
	}
	if (nrel == 0)
		FAIL("no relocations: not the static-pie kernel image?");

	/*
	 * Protections per 16K page: the union of every segment that touches
	 * the page. Segments are not page-aligned (the last .bss page also
	 * holds the start of .eh_frame_hdr, for one), so setting them one
	 * segment at a time would let a read-only segment take write access
	 * away from its neighbour. The linker script keeps W and X sections
	 * off shared pages; a page that would need both is refused.
	 */
	unsigned long npages = span / KPAGE;
	unsigned char *pprot = calloc(npages, 1);
	if (!pprot)
		FAIL("out of memory");
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0)
			continue;
		int prot = (ph[i].p_flags & PF_R ? PROT_READ : 0) |
			   (ph[i].p_flags & PF_W ? PROT_WRITE : 0) |
			   (ph[i].p_flags & PF_X ? PROT_EXEC : 0);
		for (uint64_t pg = ph[i].p_vaddr / KPAGE;
		     pg <= (ph[i].p_vaddr + ph[i].p_memsz - 1) / KPAGE; pg++)
			pprot[pg] |= prot;
	}
	for (unsigned long pg = 0; pg < npages;) {
		unsigned long end = pg + 1;
		int prot = pprot[pg];

		while (end < npages && pprot[end] == prot)
			end++;
		if ((prot & PROT_WRITE) && (prot & PROT_EXEC)) {
			free(pprot);
			FAIL("page at +0x%lx would be writable and executable",
			     pg * KPAGE);
		}
		if (mprotect(base + pg * KPAGE, (end - pg) * KPAGE, prot)) {
			free(pprot);
			FAIL("mprotect +0x%lx: %s", pg * KPAGE, strerror(errno));
		}
		if (prot & PROT_EXEC)
			sys_icache_invalidate(base + pg * KPAGE, (end - pg) * KPAGE);
		pg = end;
	}
	free(pprot);

	out->base = (unsigned long)base;
	out->image_end = (unsigned long)base + span;
	out->top = (unsigned long)base + reserve + LINOXS_ABOVE;
	out->entry = (unsigned long)base + eh->e_entry;
	out->nrelocs = nrel;
	ret = 0;
out:
	if (file != MAP_FAILED)
		munmap(file, st.st_size);
	if (fd >= 0)
		close(fd);
	if (ret && base != MAP_FAILED)
		munmap(base, reserve + LINOXS_ABOVE);
	return ret;
}

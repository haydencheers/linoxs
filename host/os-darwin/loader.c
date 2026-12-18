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
 * The range ends at 1 TiB, not wherever mmap would put it, because UML
 * derives TASK_SIZE from the top address rounded down to a 64 GiB PUD
 * (16K pages, 4 levels): a top below 64 GiB would give TASK_SIZE 0. macOS
 * arm64 processes have a 47-bit address space, so 1 TiB is free.
 */
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "internal.h"

struct linoxs_image linoxs_image;

#define LINOXS_TOP	(1UL << 40)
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
	void *want = (void *)(LINOXS_TOP - reserve);
	base = mmap(want, reserve, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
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

	/* W^X per 16K page; the linker script keeps W and X sections apart. */
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		uint64_t lo = ph[i].p_vaddr & ~(KPAGE - 1);
		uint64_t hi = round_up(ph[i].p_vaddr + ph[i].p_memsz, KPAGE);
		int prot = (ph[i].p_flags & PF_R ? PROT_READ : 0) |
			   (ph[i].p_flags & PF_W ? PROT_WRITE : 0) |
			   (ph[i].p_flags & PF_X ? PROT_EXEC : 0);
		if ((prot & PROT_WRITE) && (prot & PROT_EXEC))
			FAIL("segment %d is writable and executable", i);
		if (mprotect(base + lo, hi - lo, prot))
			FAIL("mprotect segment %d: %s", i, strerror(errno));
		if (prot & PROT_EXEC)
			sys_icache_invalidate(base + lo, hi - lo);
	}

	out->base = (unsigned long)base;
	out->image_end = (unsigned long)base + span;
	out->top = (unsigned long)base + reserve;
	out->entry = (unsigned long)base + eh->e_entry;
	out->nrelocs = nrel;
	ret = 0;
out:
	if (file != MAP_FAILED)
		munmap(file, st.st_size);
	if (fd >= 0)
		close(fd);
	if (ret && base != MAP_FAILED)
		munmap(base, reserve);
	return ret;
}

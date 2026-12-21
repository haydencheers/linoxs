// SPDX-License-Identifier: GPL-2.0
/*
 * s1pt: arm64 stage-1 translation tables in guest RAM. Lifted from the M1
 * spike (spikes/hvf-trap/src/s1pt.c) for the HVF backend (decision 0002,
 * option (a)): s1pt_remap replaces valid entries, as UML's TLB sync needs,
 * and s1pt_unmap steps over missing tables a level at a time.
 */
#include "s1pt.h"
#include <errno.h>
#include <stddef.h>

#define ENTRIES 512

static inline uint64_t *table(const s1pt *pt, uint64_t pa)
{
	return pt->mem->ptr(pt->mem->ctx, pa);
}

/* Index into the table at walk step `step` (0 = root). */
static inline unsigned idx(const s1pt *pt, unsigned step, uint64_t va)
{
	unsigned shift = 12 + 9 * (pt->levels - 1 - step);
	return (unsigned)(va >> shift) & (ENTRIES - 1);
}

static inline void store(uint64_t *slot, uint64_t v)
{
	/* single-copy atomic, so a walker on another vCPU never sees a torn entry */
	__atomic_store_n(slot, v, __ATOMIC_RELEASE);
}

int s1pt_init(s1pt *pt, const s1pt_mem *mem, unsigned va_bits)
{
	if (va_bits < 25 || va_bits > 48)
		return -EINVAL;
	pt->mem = mem;
	pt->va_bits = va_bits;
	pt->levels = (va_bits - 12 + 8) / 9;
	pt->root = mem->alloc(mem->ctx);
	pt->tables = pt->root ? 1 : 0;
	return pt->root ? 0 : -ENOMEM;
}

static void free_level(s1pt *pt, uint64_t pa, unsigned step)
{
	uint64_t *t = table(pt, pa);
	if (step + 1 < pt->levels)
		for (unsigned i = 0; i < ENTRIES; i++)
			if ((t[i] & 3) == 3)
				free_level(pt, t[i] & S1_ADDR_MASK, step + 1);
	pt->mem->free(pt->mem->ctx, pa);
	pt->tables--;
}

void s1pt_destroy(s1pt *pt)
{
	if (pt->root)
		free_level(pt, pt->root, 0);
	pt->root = 0;
}

/* Walk to the leaf table for va, creating tables if `create`. */
static uint64_t *leaf_slot(s1pt *pt, uint64_t va, int create)
{
	uint64_t pa = pt->root;
	for (unsigned step = 0; step + 1 < pt->levels; step++) {
		uint64_t *slot = &table(pt, pa)[idx(pt, step, va)];
		uint64_t d = *slot;
		if (!(d & S1_VALID)) {
			if (!create)
				return NULL;
			uint64_t n = pt->mem->alloc(pt->mem->ctx);
			if (!n)
				return NULL;
			pt->tables++;
			d = n | S1_TABLE | S1_VALID;
			store(slot, d);
		}
		pa = d & S1_ADDR_MASK;
	}
	return &table(pt, pa)[idx(pt, pt->levels - 1, va)];
}

int s1pt_map(s1pt *pt, uint64_t va, uint64_t pa, uint64_t len, uint64_t attrs)
{
	if ((va | pa | len) & (S1_PAGE - 1) || (pa & ~S1_ADDR_MASK) ||
	    (attrs & (S1_VALID | S1_TABLE | S1_ADDR_MASK)))
		return -EINVAL;
	for (uint64_t off = 0; off < len; off += S1_PAGE) {
		uint64_t *slot = leaf_slot(pt, va + off, 1);
		if (!slot)
			return -ENOMEM;
		if (*slot & S1_VALID)
			return -EEXIST;
		store(slot, (pa + off) | attrs | S1_TABLE | S1_VALID);
	}
	return 0;
}

/* Walk to the leaf table for va without creating anything. On a missing
 * table, *skip is set to the end of the VA span that table would cover, so
 * callers can step over empty ranges a whole level at a time. */
static uint64_t *leaf_slot_or_skip(s1pt *pt, uint64_t va, uint64_t *skip)
{
	uint64_t pa = pt->root;
	for (unsigned step = 0; step + 1 < pt->levels; step++) {
		uint64_t d = table(pt, pa)[idx(pt, step, va)];
		if (!(d & S1_VALID)) {
			unsigned shift = 12 + 9 * (pt->levels - 1 - step);
			*skip = (va | ((1ULL << shift) - 1)) + 1;
			return NULL;
		}
		pa = d & S1_ADDR_MASK;
	}
	return &table(pt, pa)[idx(pt, pt->levels - 1, va)];
}

uint64_t s1pt_unmap(s1pt *pt, uint64_t va, uint64_t len,
		    void (*cb)(void *arg, uint64_t va, uint64_t desc), void *arg)
{
	uint64_t n = 0, end = va + len, skip;

	for (uint64_t a = va; a < end && a >= va;) {
		uint64_t *slot = leaf_slot_or_skip(pt, a, &skip);
		if (!slot) {
			a = skip;	/* 0 on wrap: the loop test ends it */
			continue;
		}
		uint64_t d = *slot;
		if (d & S1_VALID) {
			store(slot, 0);
			n++;
			if (cb)
				cb(arg, a, d);
		}
		a += S1_PAGE;
	}
	return n;
}

int s1pt_remap(s1pt *pt, uint64_t va, uint64_t pa, uint64_t len, uint64_t attrs,
	       void (*cb)(void *arg, uint64_t va, uint64_t desc), void *arg)
{
	if ((va | pa | len) & (S1_PAGE - 1) || (pa & ~S1_ADDR_MASK) ||
	    (attrs & (S1_VALID | S1_TABLE | S1_ADDR_MASK)))
		return -EINVAL;
	for (uint64_t off = 0; off < len; off += S1_PAGE) {
		uint64_t *slot = leaf_slot(pt, va + off, 1);
		if (!slot)
			return -ENOMEM;
		uint64_t old = *slot;
		uint64_t d = (pa + off) | attrs | S1_TABLE | S1_VALID;
		if (old == d)
			continue;
		if (old & S1_VALID) {
			/* break-before-make: invalid first, then the new entry;
			 * the caller's TLB invalidation runs before the guest does */
			store(slot, 0);
			if (cb)
				cb(arg, va + off, old);
		}
		store(slot, d);
	}
	return 0;
}

uint64_t s1pt_lookup(const s1pt *pt, uint64_t va)
{
	uint64_t *slot = leaf_slot((s1pt *)pt, va, 0);
	return slot && (*slot & S1_VALID) ? *slot : 0;
}

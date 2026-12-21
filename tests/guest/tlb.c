// SPDX-License-Identifier: GPL-2.0
/*
 * tlb: madvise(MADV_DONTNEED) on private anonymous memory must drop the page,
 * so the next read sees zero (Linux semantics). The host unmaps the page from
 * the stage-1 tables and has to invalidate the TLB through the shim: if it
 * does not, the stale translation still reaches the old page and we read 0x55.
 */
#include "rt.h"

int cmain(long *sp)
{
	(void)sp;
	int fails = 0;
	volatile uint8_t *p = (uint8_t *)sys6(SYS_mmap, 0, 3 * 4096, PROT_READ | PROT_WRITE,
					      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	for (int round = 0; round < 1000; round++) {
		p[4096] = 0x55;			/* fault in, TLB entry now cached */
		if (p[4096] != 0x55)
			fails++;
		sys3(SYS_madvise, p + 4096, 4096, MADV_DONTNEED);
		if (p[4096] != 0)		/* must fault again and read zero */
			fails++;
	}
	/* whole-range drop: more pages than the host does one by one */
	volatile uint8_t *q = (uint8_t *)sys6(SYS_mmap, 0, 512 * 4096, PROT_READ | PROT_WRITE,
					      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	for (int i = 0; i < 512; i++)
		q[i * 4096] = 0xaa;
	sys3(SYS_madvise, q, 512 * 4096, MADV_DONTNEED);
	for (int i = 0; i < 512; i++)
		if (q[i * 4096] != 0)
			fails++;
	puts_("tlb: fails ");
	putu((unsigned long)fails);
	puts_("\n");
	return fails ? 1 : 0;
}

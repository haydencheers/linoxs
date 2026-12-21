// SPDX-License-Identifier: GPL-2.0
/*
 * demand: anonymous memory and stack that are only mapped when touched.
 * mmap 32 MiB anonymous (nothing mapped yet), write every 4 KiB page, read
 * it back; then grow the stack by 256 KiB, past the pages the loader mapped.
 * Exit 0 on success.
 */
#include "rt.h"

#define MIB (1024UL * 1024)

static unsigned long stack_probe(int depth)
{
	volatile char buf[4096];
	buf[0] = (char)depth;
	buf[4095] = (char)depth;
	if (depth == 0)
		return buf[0];
	return stack_probe(depth - 1) + buf[4095];
}

int cmain(long *sp)
{
	(void)sp;
	size_t len = 32 * MIB;
	uint8_t *p = (uint8_t *)sys6(SYS_mmap, 0, (long)len, PROT_READ | PROT_WRITE,
				     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if ((long)p < 0 && (long)p > -4096) {
		puts_("demand: mmap failed\n");
		return 1;
	}
	puts_("demand: mmap 32 MiB at ");
	puthex((unsigned long)p);
	puts_("\n");
	for (size_t off = 0; off < len; off += 4096)
		p[off] = (uint8_t)(off >> 12);
	unsigned long bad = 0;
	for (size_t off = 0; off < len; off += 4096)
		if (p[off] != (uint8_t)(off >> 12) || p[off + 1] != 0)
			bad++;
	puts_("demand: touched ");
	putu(len / 4096);
	puts_(" pages, bad ");
	putu(bad);
	puts_("\n");
	unsigned long s = stack_probe(64);	/* ~260 KiB of stack */
	puts_("demand: stack probe ");
	putu(s);
	puts_("\n");
	return bad == 0 && s == 64UL * 65 / 2 ? 0 : 1;
}

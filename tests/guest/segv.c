// SPDX-License-Identifier: GPL-2.0
/*
 * segv: touching memory after munmap must not succeed. Expected result: the
 * host reports SIGSEGV at the unmapped address and exits with status 139.
 */
#include "rt.h"

int cmain(long *sp)
{
	(void)sp;
	volatile uint8_t *p = (uint8_t *)sys6(SYS_mmap, 0, 4096, PROT_READ | PROT_WRITE,
					      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	p[0] = 1;
	sys3(SYS_munmap, p, 4096, 0);
	puts_("segv: touching unmapped page\n");
	p[0] = 2;
	puts_("segv: FAIL, write to unmapped page succeeded\n");
	return 1;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * kprobe: the shim is mapped EL1-only (TTBR1, AP = EL1 only). A read from EL0
 * must fault. Expected: host reports SIGSEGV (permission fault), status 139.
 */
#include "rt.h"

int cmain(long *sp)
{
	(void)sp;
	volatile unsigned *shim = (volatile unsigned *)0xffffffffffe00000UL;
	puts_("kprobe: reading the shim from EL0\n");
	unsigned v = *shim;
	puts_("kprobe: FAIL, read ");
	puthex(v);
	puts_("\n");
	return 1;
}

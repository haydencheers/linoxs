// SPDX-License-Identifier: GPL-2.0
/*
 * bench: N trivial syscalls (getppid via raw svc), N = argv[1] or 1,000,000.
 * The loop body is the same as bench/m0/workloads/00-syscall.sh's: svc with
 * x8 = 173, nothing else.
 */
#include "rt.h"

int cmain(long *sp)
{
	long n = sp[0] > 1 ? atol_(((char **)(sp + 1))[1]) : 1000000;
	long acc = 0;
	for (long i = 0; i < n; i++)
		acc += sys0(SYS_getppid);
	return acc == n ? 0 : 1;
}

// SPDX-License-Identifier: GPL-2.0
/* Registers and system calls survive interruption: processes, twice as many
 * as CPUs, hold a value of their own in every register while the timer and
 * other CPUs stop them, and check that each system call happened just once.
 * argv[1]: seconds (default 2). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "m3.h"

/* Fill x3-x17, x19-x28 and v0-v31 from SEED, spin, make an lseek by +1 on fd
 * X, spin, and compare. Returns the sum of differences: 0 if all is well. */
static uint64_t round_(uint64_t seed, long fd, long *at)
{
	uint64_t bad;
	register uint64_t s __asm__("x1") = seed;
	register long f __asm__("x2") = fd;
	register long *p __asm__("x0") = at;

	__asm__ volatile(
	"	stp	x0, x2, [sp, #-32]!\n"
	"	str	x1, [sp, #16]\n"
	".irp n,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,19,20,21,22,23,24,25,26,27,28\n"
	"	add	x\\n, x1, #\\n\n"
	".endr\n"
	".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
	"	add	x0, x1, #(\\n + 64)\n"
	"	dup	v\\n\\().2d, x0\n"
	".endr\n"
	"	mov	x0, #20000\n"
	"1:	subs	x0, x0, #1\n"
	"	b.ne	1b\n"
	"	ldr	x0, [sp, #8]\n"
	"	mov	x1, #1\n"
	"	mov	x2, #1\n"		/* SEEK_CUR */
	"	mov	x8, #62\n"		/* lseek */
	"	svc	#0\n"
	"	ldr	x8, [sp]\n"
	"	str	x0, [x8]\n"
	"	ldr	x1, [sp, #16]\n"
	"	add	x8, x1, #8\n"
	"	mov	x0, #20000\n"
	"2:	subs	x0, x0, #1\n"
	"	b.ne	2b\n"
	"	mov	x2, #0\n"
	".irp n,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,19,20,21,22,23,24,25,26,27,28\n"
	"	add	x0, x1, #\\n\n"
	"	eor	x0, x0, x\\n\n"
	"	orr	x2, x2, x0\n"
	".endr\n"
	".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
	"	add	x3, x1, #(\\n + 64)\n"
	"	umov	x0, v\\n\\().d[0]\n"
	"	eor	x0, x0, x3\n"
	"	orr	x2, x2, x0\n"
	"	umov	x0, v\\n\\().d[1]\n"
	"	eor	x0, x0, x3\n"
	"	orr	x2, x2, x0\n"
	".endr\n"
	"	add	sp, sp, #32\n"
	: "+r"(f), "+r"(s), "+r"(p) :
	: "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
	  "x16", "x17", "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28",
	  "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13",
	  "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
	  "v26", "v27", "v28", "v29", "v30", "v31", "cc", "memory");
	bad = (uint64_t)f;
	return bad;
}

int main(int argc, char **argv)
{
	int secs = argc > 1 ? atoi(argv[1]) : 2, n = 2 * (int)sysconf(_SC_NPROCESSORS_ONLN), bad = 0, st;
	time_t end = time(NULL) + secs;

	for (int i = 0; i < n; i++) {
		if (fork())
			continue;
		char name[] = "/tmp/regsXXXXXX";
		long fd = mkstemp(name), at, calls = 0;
		uint64_t seed = (uint64_t)getpid() * 0x9e3779b97f4a7c15ull;

		unlink(name);
		while (time(NULL) < end) {
			uint64_t d = round_(seed + (uint64_t)calls, fd, &at);
			if (d || at != ++calls) {
				printf("registers differ by %#llx, or call %ld came back as %ld\n",
				       (unsigned long long)d, calls, at);
				_exit(1);
			}
		}
		_exit(fd < 0 || !calls);
	}
	while (wait(&st) > 0)
		bad += st != 0;
	CHECK(!bad, "registers and system calls survive interruption");
	DONE();
}

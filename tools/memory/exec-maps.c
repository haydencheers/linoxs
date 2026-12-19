// SPDX-License-Identifier: GPL-2.0
/*
 * macOS keeps memory for every executable mapping of shared memory
 * (docs/upstream-bugs.md, 15). An ordinary program; no VM, no entitlement.
 *
 *   clang -o build/exec-maps tools/memory/exec-maps.c
 *   build/exec-maps 10000 x      executable: about 5 MB are lost until a restart
 *   build/exec-maps 10000        not executable: none
 *
 * Compare the "inuse" column of  zprint data.kalloc.512  before and after.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	long n = argc > 1 ? atol(argv[1]) : 0;
	int prot = PROT_READ | (argc > 2 ? PROT_EXEC : 0), fd;

	fd = shm_open("/exec-maps", O_RDWR | O_CREAT | O_EXCL, 0600);
	shm_unlink("/exec-maps");
	if (fd < 0 || ftruncate(fd, 16384))
		return perror("shared memory"), 1;
	for (long i = 0; i < n; i++) {
		void *p = mmap(NULL, 16384, prot, MAP_SHARED, fd, 0);
		if (p == MAP_FAILED)
			return perror("mmap"), 1;
		munmap(p, 16384);
	}
	return 0;
}

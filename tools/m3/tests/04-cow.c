// SPDX-License-Identifier: GPL-2.0
/* copy-on-write: after fork, writes on either side stay private; many
 * pages; a child of a child. */
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "m3.h"
#define N (8 << 20)
int main(void)
{
	char *heap = malloc(N);
	memset(heap, 'p', N);
	static char data[65536] = { 'd' };
	char *shared = mmap(NULL, 16384, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	shared[0] = 0;
	int st;
	pid_t p = fork();
	if (p == 0) {
		long bad = 0;
		for (long i = 0; i < N; i++)
			bad += heap[i] != 'p';
		memset(heap, 'c', N);
		data[0] = 'c';
		shared[0] = 'c';
		pid_t q = fork();
		if (q == 0) {
			_exit(heap[N - 1] == 'c' && data[0] == 'c' ? 0 : 1);
		}
		int s2;
		waitpid(q, &s2, 0);
		_exit(bad ? 2 : WEXITSTATUS(s2));
	}
	waitpid(p, &st, 0);
	long bad = 0;
	for (long i = 0; i < N; i++)
		bad += heap[i] != 'p';
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child saw the parent's 8 MiB and its own writes (status %d)", WEXITSTATUS(st));
	CHECK(bad == 0 && data[0] == 'd', "parent's 8 MiB heap and .data unchanged by the child's writes (%ld wrong)", bad);
	CHECK(shared[0] == 'c', "MAP_SHARED page is shared across fork");
	DONE();
}

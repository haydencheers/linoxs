// SPDX-License-Identifier: GPL-2.0
/* preemption: a child spinning in user code is preempted by the timer, so
 * the parent's sleep ends on time and it can kill the child. */
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "m3.h"
int main(void)
{
	struct timespec t0, t1;
	int st;
	pid_t p = fork();
	if (p == 0)
		for (volatile unsigned long i = 0;; i++)
			;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	usleep(200000);
	clock_gettime(CLOCK_MONOTONIC, &t1);
	double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
	kill(p, SIGKILL);
	waitpid(p, &st, 0);
	CHECK(ms >= 199 && ms < 1000 && WTERMSIG(st) == SIGKILL,
	      "parent slept %.0f ms (200 asked) while a child spun, then killed it", ms);
	DONE();
}

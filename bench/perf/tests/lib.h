/* SPDX-License-Identifier: GPL-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
static inline double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}
/* One figure: "M name value unit up|down" (down: lower is better) */
static inline void metric(const char *name, double v, const char *unit, const char *better)
{
	printf("M %s %.6g %s %s\n", name, v, unit, better);
	fflush(stdout);
}
static inline void die(const char *what)
{
	fprintf(stderr, "%s: %s\n", what, strerror(errno));
	exit(1);
}

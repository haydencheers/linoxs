// SPDX-License-Identifier: GPL-2.0
/* Timings, not checks: syscall round trip (getppid), page fault on fresh
 * anonymous memory, fork+exit+wait, fork+exec+wait. Measured inside the
 * guest with clock_gettime(CLOCK_MONOTONIC); best of 5 batches. */
#include <stdint.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "m3.h"
static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}
#define BEST(n, body) ({ double b_ = 1e30;				\
	for (int r_ = 0; r_ < 5; r_++) {				\
		double t0_ = now();					\
		for (int i_ = 0; i_ < (n); i_++) { body; }		\
		double t_ = (now() - t0_) / (n);			\
		if (t_ < b_) b_ = t_;					\
	}								\
	b_; })
int main(void)
{
	double sc = BEST(20000, syscall(SYS_getppid));
	printf("TIME  getppid round trip: %.0f ns\n", sc);

	const long pages = 512, psz = sysconf(_SC_PAGESIZE);
	double pf = 1e30;
	for (int r = 0; r < 5; r++) {
		char *m = mmap(NULL, pages * psz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		double t0 = now();
		for (long i = 0; i < pages; i++)
			m[i * psz] = 1;
		double t = (now() - t0) / pages;
		if (t < pf) pf = t;
		munmap(m, pages * psz);
	}
	printf("TIME  first-touch write fault (%ld-byte page): %.0f ns\n", psz, pf);

	int st;
	double fk = BEST(50, { pid_t p = fork(); if (!p) _exit(0); waitpid(p, &st, 0); });
	printf("TIME  fork+_exit+wait: %.0f us\n", fk / 1e3);
	double fe = BEST(20, { pid_t p = fork(); if (!p) { execl("/bin/true", "true", (char *)0); _exit(127); } waitpid(p, &st, 0); });
	printf("TIME  fork+exec(/bin/true)+wait: %.0f us\n", fe / 1e3);
	fflush(stdout);
	DONE();
}

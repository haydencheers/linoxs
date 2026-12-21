// SPDX-License-Identifier: GPL-2.0
/* Clocks read without a system call (the vDSO) agree with the system call:
 * a system call's answer always lies between vDSO reads made just before and
 * just after it. Also after the clock is set, and in a time namespace. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "m3.h"
#ifndef CLONE_NEWTIME
#define CLONE_NEWTIME 0x80
#endif

static long long ns(const struct timespec *t)
{
	return t->tv_sec * 1000000000LL + t->tv_nsec;
}
static long long fast(int c)
{
	struct timespec t;
	clock_gettime(c, &t);
	return ns(&t);
}
static long long slow(int c)
{
	struct timespec t;
	syscall(SYS_clock_gettime, c, &t);
	return ns(&t);
}

/* Interleave for some milliseconds, so that many timer ticks (updates of
 * the data page) fall in between. */
static void ordered(int c, const char *name, const char *when, int ms)
{
	long long end = slow(CLOCK_MONOTONIC) + ms * 1000000LL;
	long long last = fast(c), worst = 0;
	long n = 0, bad = 0;

	while (slow(CLOCK_MONOTONIC) < end) {
		for (int i = 0; i < 50; i++, n++) {
			long long s = slow(c), f = fast(c);

			if (s < last || f < s) {
				bad++;
				if (last - s > worst) worst = last - s;
				if (s - f > worst) worst = s - f;
			}
			last = f;
		}
		if (n % 1000 == 0)
			usleep(1000);
	}
	CHECK(n > 1000 && bad == 0, "%s%s: %ld pairs in order (%ld not, worst %lld ns)",
	      name, when, n, bad, worst);
}

static void all(const char *when, int ms)
{
	ordered(CLOCK_REALTIME, "REALTIME", when, ms);
	ordered(CLOCK_MONOTONIC, "MONOTONIC", when, ms);
	ordered(CLOCK_MONOTONIC_RAW, "MONOTONIC_RAW", when, ms);
	ordered(CLOCK_BOOTTIME, "BOOTTIME", when, ms);
	ordered(CLOCK_TAI, "TAI", when, ms);
	ordered(CLOCK_REALTIME_COARSE, "REALTIME_COARSE", when, ms);
	ordered(CLOCK_MONOTONIC_COARSE, "MONOTONIC_COARSE", when, ms);
}

int main(void)
{
	struct timespec r, r2, set;
	struct timeval tv;
	long long a, b;
	int st, fd;
	pid_t p;

	all("", 300);

	a = slow(CLOCK_MONOTONIC);
	for (int i = 0; i < 100000; i++)
		fast(CLOCK_MONOTONIC);
	b = slow(CLOCK_MONOTONIC);
	CHECK((b - a) / 100000 < 300, "clock_gettime makes no system call (%lld ns)",
	      (b - a) / 100000);

	a = slow(CLOCK_REALTIME);
	gettimeofday(&tv, NULL);
	b = slow(CLOCK_REALTIME);
	CHECK(tv.tv_sec * 1000000LL + tv.tv_usec >= a / 1000 &&
	      tv.tv_sec * 1000000LL + tv.tv_usec <= b / 1000, "gettimeofday agrees");
	clock_getres(CLOCK_MONOTONIC, &r);
	syscall(SYS_clock_getres, CLOCK_MONOTONIC, &r2);
	CHECK(ns(&r) == ns(&r2), "clock_getres agrees (%lld ns)", ns(&r));
	errno = 0;
	CHECK(clock_gettime(9999, &r) == -1 && errno == EINVAL, "an unknown clock gives EINVAL");
	CHECK(clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &r) == 0, "CPU clocks still work");

	/* The counter against real sleep */
	a = fast(CLOCK_MONOTONIC);
	usleep(500000);
	b = fast(CLOCK_MONOTONIC) - a;
	CHECK(b >= 500000000 && b < 700000000, "a 500 ms sleep takes %lld ms", b / 1000000);

	clock_gettime(CLOCK_REALTIME, &set);
	set.tv_sec += 1000;
	a = fast(CLOCK_MONOTONIC);
	CHECK(clock_settime(CLOCK_REALTIME, &set) == 0, "set the clock 1000 s ahead");
	b = fast(CLOCK_REALTIME);
	CHECK(b >= ns(&set) && b < ns(&set) + 1000000000 &&
	      fast(CLOCK_MONOTONIC) - a < 1000000000, "the new time shows at once, MONOTONIC does not jump");
	ordered(CLOCK_REALTIME, "REALTIME", " after setting it", 100);
	clock_gettime(CLOCK_REALTIME, &set);
	set.tv_sec -= 1000;
	clock_settime(CLOCK_REALTIME, &set);

	p = fork();
	if (p == 0) {
		failures = 0;
		a = fast(CLOCK_MONOTONIC);
		if (unshare(CLONE_NEWTIME) < 0) {
			CHECK(0, "unshare(CLONE_NEWTIME): %s", strerror(errno));
			_exit(failures);
		}
		fd = open("/proc/self/timens_offsets", O_WRONLY);
		CHECK(fd >= 0 && write(fd, "monotonic 5000 0\n", 17) == 17, "time namespace 5000 s ahead");
		close(fd);
		p = fork();
		if (p == 0) {
			failures = 0;
			b = fast(CLOCK_MONOTONIC) - a;
			CHECK(b > 5000000000000LL && b < 5010000000000LL,
			      "its MONOTONIC is ahead by %lld s", b / 1000000000);
			all(" in a time namespace", 100);
			_exit(failures);
		}
		waitpid(p, &st, 0);
		_exit(failures + (WIFEXITED(st) ? WEXITSTATUS(st) : 100));
	}
	waitpid(p, &st, 0);
	failures += WIFEXITED(st) ? WEXITSTATUS(st) : 100;
	DONE();
}

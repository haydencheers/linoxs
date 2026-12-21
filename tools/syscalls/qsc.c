// SPDX-License-Identifier: GPL-2.0
/* qsc: plan P.8 spike. The same calls as sc.c, through the system call queue
 * (LINOXS_QUEUE=1 on the Mac) and, for comparison, the ordinary way. Built
 * static inside Linux: gcc -O2 -static -o qsc qsc.c */
#define _GNU_SOURCE
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <signal.h>
#include <string.h>
#include <errno.h>

enum { Q_FREE, Q_POSTED, Q_TAKEN, Q_DONE };
struct qline {
	_Atomic uint32_t state;
	uint32_t pad;
	uint64_t cookie, nr, a[6];
	int64_t ret;
} __attribute__((aligned(128)));

static struct qline line;
static long fallbacks;
static int plain;	/* "stress plain": the same, without the queue */

static long q_register(void)
{
	if (plain)
		return 0;
	register long x0 __asm__("x0") = (long)&line;
	register long x8 __asm__("x8") = 0x4c51;

	line.cookie = 0x3151534f584e494cULL;
	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8) : "memory");
	return x0;
}



static long qcall(long nr, long a0, long a1, long a2)
{
	if (plain) {
		long r = syscall(nr, a0, a1, a2);
		return r < 0 ? -errno : r;
	}
	line.nr = nr;
	line.a[0] = a0; line.a[1] = a1; line.a[2] = a2;
	atomic_store_explicit(&line.state, Q_POSTED, memory_order_release);
	for (int i = 0;; i++) {
		uint32_t s = atomic_load_explicit(&line.state, memory_order_acquire);
		if (s == Q_DONE) {
			long r = line.ret;
			atomic_store_explicit(&line.state, Q_FREE, memory_order_relaxed);
			return r;
		}
		if (i == 20000) {	/* no one took it: the ordinary way */
			uint32_t want = Q_POSTED;
			if (atomic_compare_exchange_strong(&line.state, &want, Q_FREE)) {
				fallbacks++;
				return syscall(nr, a0, a1, a2);
			}
		}
		__asm__ volatile("yield");
	}
}

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

#define T(name, n, call) do { double t = now(); for (int i = 0; i < (n); i++) { call; } \
	printf("%s %.1f\n", name, (now() - t) / (n)); } while (0)

static volatile int alarms;
static void on_alarm(int s) { (void)s; alarms++; }

/* Queued calls that block (a switch away meanwhile), are interrupted by a
 * signal (EINTR after the handler ran), and race a writer on another CPU. */
static int stress(void)
{
	int p[2], bad = 0;
	char c;
	struct sigaction sa = { .sa_handler = on_alarm };

	setvbuf(stdout, NULL, _IONBF, 0);
	if (q_register())
		return printf("no queue\n"), 1;
	(void)!pipe(p);
	sigaction(SIGALRM, &sa, NULL);
	pid_t w = fork();
	if (!w) {
		for (int i = 0; i < 2000; i++) {
			c = (char)i;
			(void)!write(p[1], &c, 1);
			if (!(i % 100))
				usleep(2000);
		}
		_exit(0);
	}
	close(p[1]);
	printf("stress: forked\n");
	if (q_register())	/* the child's copy of the page is its own now */
		return printf("no queue after fork\n"), 1;
	for (int i = 0; i < 2000;) {
		long r = qcall(SYS_read, p[0], (long)&c, 1);
		if (r == -EINTR)
			continue;
		if (r != 1 || c != (char)i)
			bad++;
		i++;
		if (getenv("QSC_TRACE") && !(i % 100))
			printf("%d ", i);
	}
	printf("stress: read all\n");
	ualarm(1000, 0);
	long r = qcall(SYS_read, p[0], (long)&c, 1);	/* EOF: 0 */
	struct timespec ts = { 0, 5000000 };
	(void)r;
	nanosleep(&ts, NULL);
	int intr = 0;
	int q[2];
	(void)!pipe(q);
	ualarm(20000, 0);
	r = qcall(SYS_read, q[0], (long)&c, 1);		/* blocks until the alarm */
	intr = r == -EINTR;
	printf("stress: %d wrong, interrupted %s, alarms %d, fallbacks %ld\n", bad, intr ? "yes" : "NO", alarms, fallbacks);
	return bad || !intr;
}

int main(int argc, char **argv)
{
	plain = argc > 2 && !strcmp(argv[2], "plain");
	if (argc > 1 && !strcmp(argv[1], "stress"))
		return stress();
	char b[4096];
	int z = open("/dev/zero", O_RDONLY), p[2], n = argc > 1 ? atoi(argv[1]) : 500000;
	long r;

	(void)!pipe(p);
	T("getppid", n, syscall(SYS_getppid));
	T("read_1B_zero", n, (void)!read(z, b, 1));
	r = q_register();
	if (r) {
		printf("no queue (%ld)\n", r);
		return 0;
	}
	if (qcall(SYS_getppid, 0, 0, 0) != getppid())
		printf("queue: wrong answer\n");
	T("q_getppid", n, qcall(SYS_getppid, 0, 0, 0));
	T("q_read_1B_zero", n, qcall(SYS_read, z, (long)b, 1));
	T("q_pipe_write+read_2calls", n / 2, (qcall(SYS_write, p[1], (long)b, 1), qcall(SYS_read, p[0], (long)b, 1)));
	printf("fallbacks %ld\n", fallbacks);
	return 0;
}

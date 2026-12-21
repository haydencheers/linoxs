// SPDX-License-Identifier: GPL-2.0
/*
 * Several CPUs (decision 0009): the races that only exist when threads of
 * one program, and the kernel on their behalf, really run at the same time.
 * With one CPU everything here passes trivially, except the speed-up check,
 * which is skipped.
 *
 * argv[1]: seconds per race (default 1).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "m3.h"

#define MAXT 16
static int ncpu, nthr;
static double secs = 1;
static long pg;

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void spin_us(int us)
{
	double t = now() + us / 1e6;
	while (now() < t)
		;
}

/* ---- threads run at the same time ---- */
static void *burn(void *a)
{
	volatile unsigned long x = 1;
	for (long i = 0; i < (long)a; i++)
		x = x * 31 + 7;
	return NULL;
}

static void parallel(void)
{
	pthread_t t[MAXT];
	double t1, tn;
	int n = nthr > 4 ? 4 : nthr;

	burn((void *)20000000L);
	t1 = now(); burn((void *)100000000L); t1 = now() - t1;
	tn = now();
	for (int i = 0; i < n; i++)
		pthread_create(&t[i], NULL, burn, (void *)100000000L);
	for (int i = 0; i < n; i++)
		pthread_join(t[i], NULL);
	tn = now() - tn;
	if (ncpu == 1)
		printf("SKIP  one CPU: no speed-up to measure\n");
	else
		CHECK(n * t1 / tn > n * 0.6, "%d threads do %.1f times the work of one (%.0f ms, one alone %.0f ms)",
		      n, n * t1 / tn, tn * 1e3, t1 * 1e3);
}

/* ---- writers that survive their page going away ---- */
static _Atomic int stop;
static _Thread_local sigjmp_buf jb;
static _Thread_local volatile int armed;
static _Atomic long faults, writes;

static void segv(int s, siginfo_t *si, void *u)
{
	(void)si; (void)u;
	if (!armed) {
		signal(s, SIG_DFL);
		return;
	}
	faults++;
	siglongjmp(jb, 1);
}

static void arm_segv(void)
{
	struct sigaction sa = { .sa_sigaction = segv, .sa_flags = SA_SIGINFO | SA_NODEFER };
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
}

static _Atomic(uint64_t *) target;

static void *writer(void *a)
{
	long id = (long)a, n = 0;
	for (;;) {
		sigsetjmp(jb, 1);
		armed = 1;
		while (!stop) {
			uint64_t *p = target;
			if (p)
				for (int i = 0; i < 64; i++)
					((volatile uint64_t *)p)[id * 8] = 0xdead000000000000ULL + ++n;
		}
		armed = 0;
		writes += n;
		return NULL;
	}
}

static void start(pthread_t *t, int n, void *(*f)(void *))
{
	stop = 0; faults = 0; writes = 0;
	for (long i = 0; i < n; i++)
		pthread_create(&t[i], NULL, f, (void *)i);
}

static void finish(pthread_t *t, int n)
{
	stop = 1;
	for (int i = 0; i < n; i++)
		pthread_join(t[i], NULL);
}

/* After mprotect(PROT_READ) returns, no thread's write may land. */
static void race_mprotect(void)
{
	pthread_t t[MAXT];
	int n = nthr - 1 > 0 ? nthr - 1 : 1;
	long rounds = 0, late = 0, lost = 0;
	uint64_t a[MAXT], *p = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	memset(p, 0, pg);
	target = p;
	start(t, n, writer);
	for (double end = now() + secs; now() < end; rounds++) {
		mprotect(p, pg, PROT_READ);
		for (int i = 0; i < n; i++)
			a[i] = ((volatile uint64_t *)p)[i * 8];
		spin_us(rounds % 8);
		for (int i = 0; i < n; i++)
			late += ((volatile uint64_t *)p)[i * 8] != a[i];
		mprotect(p, pg, PROT_READ | PROT_WRITE);
		spin_us(2);
	}
	finish(t, n);
	target = NULL;
	for (int i = 0; i < n; i++)
		lost += p[i * 8] == 0;
	CHECK(late == 0, "mprotect stops writers on other CPUs: %ld rounds, %ld late writes (%ld faults, %ld writes)",
	      rounds, late, (long)faults, (long)writes);
	munmap(p, pg);
}

/* After munmap returns the page is someone else's: no write may reach it. */
static void race_munmap(void)
{
	pthread_t t[MAXT];
	int n = nthr - 1 > 0 ? nthr - 1 : 1;
	long rounds = 0, bad = 0;

	target = NULL;
	start(t, n, writer);
	for (double end = now() + secs; now() < end; rounds++) {
		uint64_t *p = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		p[0] = 1;
		target = p;
		spin_us(3);
		uint64_t *q;
		if (rounds & 1) {
			munmap(p, pg);
			/* reuses the page just freed, at another address */
			q = mmap((void *)0x200000000000, pg, PROT_READ | PROT_WRITE,
				 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		} else {
			/* same address, at once: old page gone, new page there */
			mprotect(p, pg, PROT_NONE);
			madvise(p, pg, MADV_DONTNEED);
			q = mmap((void *)0x200000000000, pg, PROT_READ | PROT_WRITE,
				 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		}
		for (int k = 0; k < 3; k++) {
			for (long i = 0; i < pg / 8; i++)
				bad += ((volatile uint64_t *)q)[i] != 0;
			if (k == 0)
				((volatile uint64_t *)q)[pg / 8 - 1] = 0; /* make it a real page */
			spin_us(2);
		}
		target = NULL;
		if (!(rounds & 1))
			munmap(p, pg);
		munmap(q, pg);
	}
	finish(t, n);
	CHECK(bad == 0, "a page unmapped by one thread is out of the others' reach: %ld rounds, %ld stray words (%ld faults)",
	      rounds, bad, (long)faults);
}

/*
 * The narrowest window: pages freed inside a system call and taken by other
 * processes before that call returns. Writers keep writing all over a
 * region that the main thread keeps giving back; scavengers, separate
 * processes, take pages as fast as they can and look for strangers' writes.
 */
#define RPAGES 1024
static void *region_writer(void *a)
{
	unsigned long x = (long)a + 1, n = 0;
	uint64_t *r = target;
	while (!stop) {
		x = x * 6364136223846793005UL + 1442695040888963407UL;
		((volatile uint64_t *)r)[(x >> 40) % RPAGES * (pg / 8) + 5] = 0xdeadbeefUL + n++;
	}
	writes += n;
	return NULL;
}

static void race_reuse(void)
{
	pthread_t t[MAXT];
	pid_t c[MAXT];
	int half = nthr / 2 > 0 ? nthr / 2 : 1;
	long rounds = 0;
	/* stop, pages looked at, strays found */
	_Atomic long *sh = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	uint64_t *r = mmap(NULL, RPAGES * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	for (int i = 0; i < half; i++)
		if ((c[i] = fork()) == 0) {
			while (!sh[0]) {
				enum { N = 64 };
				volatile uint64_t *q = mmap(NULL, N * pg, PROT_READ | PROT_WRITE,
					MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
				for (int k = 0; k < 20; k++)
					for (int j = 0; j < N; j++)
						if (q[j * (pg / 8) + 5]) {
							sh[2]++;
							q[j * (pg / 8) + 5] = 0;
						}
				sh[1] += N;
				munmap((void *)q, N * pg);
			}
			_exit(0);
		}
	target = r;
	start(t, half, region_writer);
	for (double end = now() + secs; now() < end; rounds++)
		madvise(r, RPAGES * pg, MADV_DONTNEED);
	finish(t, half);
	sh[0] = 1;
	for (int i = 0; i < half; i++)
		waitpid(c[i], NULL, 0);
	target = NULL;
	CHECK(sh[2] == 0, "pages given back while threads write to them: %ld rounds, %ld writes; %ld pages taken by other processes, %ld had strangers' writes",
	      rounds, (long)writes, (long)sh[1], (long)sh[2]);
	munmap(r, RPAGES * pg);
}

/* Same, but the writer is the kernel: read(2) into the vanishing buffer. */
static _Atomic(char *) kbuf;
static long klen;
static int pattern_fd;
static _Atomic long kreads, kefault;

static void *kreader(void *a)
{
	(void)a;
	while (!stop) {
		char *b = kbuf;
		if (!b)
			continue;
		long r = pread(pattern_fd, b, klen, 0);
		if (r > 0) kreads++; else kefault++;
	}
	return NULL;
}

static void race_copy(void)
{
	pthread_t t[MAXT];
	int n = nthr - 1 > 0 ? nthr - 1 : 1;
	long rounds = 0, bad = 0;
	char *pat;

	klen = 4 * pg;
	pattern_fd = memfd_create("pattern", 0);
	pat = malloc(klen);
	memset(pat, 0xA5, klen);
	if (write(pattern_fd, pat, klen) != klen)
		CHECK(0, "write the pattern");
	kbuf = NULL; kreads = kefault = 0;
	start(t, n, kreader);
	for (double end = now() + secs; now() < end; rounds++) {
		char *p = mmap(NULL, klen, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		kbuf = p;
		spin_us(rounds % 40);
		munmap(p, klen);
		char *q = mmap((void *)0x200000000000, klen, PROT_READ | PROT_WRITE,
			       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_POPULATE, -1, 0);
		for (int k = 0; k < 3; k++)
			for (long i = 0; i < klen; i += 8)
				bad += *(volatile uint64_t *)(q + i) != 0;
		kbuf = NULL;
		munmap(q, klen);
	}
	finish(t, n);
	close(pattern_fd);
	free(pat);
	CHECK(bad == 0, "read(2) into a buffer another thread unmaps hits no other page: %ld rounds, %ld stray words (%ld reads, %ld EFAULT)",
	      rounds, bad, (long)kreads, (long)kefault);
}

/* fork while threads write: the child's copy does not move under it. */
static void race_fork(void)
{
	pthread_t t[MAXT];
	int n = nthr - 1 > 0 ? nthr - 1 : 1, bad = 0;
	long rounds = 0;
	uint64_t *p = mmap(NULL, pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	memset(p, 0, pg);
	target = p;
	start(t, n, writer);
	for (double end = now() + secs; now() < end; rounds++) {
		pid_t c = fork();
		if (c == 0) {
			uint64_t a[MAXT];
			int b = 0;
			for (int i = 0; i < n; i++)
				a[i] = ((volatile uint64_t *)p)[i * 8];
			spin_us(100);
			for (int i = 0; i < n; i++)
				b |= ((volatile uint64_t *)p)[i * 8] != a[i];
			_exit(b);
		}
		int st = -1;
		waitpid(c, &st, 0);
		bad += st != 0;
	}
	finish(t, n);
	target = NULL;
	munmap(p, pg);
	CHECK(bad == 0, "fork while %d threads write: child's memory stands still (%ld forks, %d bad)", n, rounds, bad);
}

/* ---- locks and wake-ups ---- */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static long counter;
static _Atomic long acounter;
static int turn;

static void *locker(void *a)
{
	(void)a;
	for (int i = 0; i < 100000; i++) {
		pthread_mutex_lock(&mu);
		counter++;
		pthread_mutex_unlock(&mu);
		acounter++;
	}
	return NULL;
}

static void *pingpong(void *a)
{
	long me = (long)a;
	for (int i = 0; i < 2000; i++) {
		pthread_mutex_lock(&mu);
		while (turn != me)
			pthread_cond_wait(&cv, &mu);
		turn = (turn + 1) % 3;
		pthread_cond_broadcast(&cv);
		pthread_mutex_unlock(&mu);
	}
	return NULL;
}

/* A robust mutex whose owner dies: FUTEX cmpxchg in the kernel */
static pthread_mutex_t rmu;
static void *die_with_lock(void *a)
{
	(void)a;
	if (pthread_mutex_lock(&rmu) == EOWNERDEAD)
		pthread_mutex_consistent(&rmu);
	return NULL;
}

static void locks(void)
{
	pthread_t t[MAXT];
	int n = nthr;

	for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, locker, NULL);
	for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
	CHECK(counter == 100000L * n && acounter == 100000L * n, "mutex and atomic counters: %ld and %ld of %ld",
	      counter, (long)acounter, 100000L * n);
	for (long i = 0; i < 3; i++) pthread_create(&t[i], NULL, pingpong, (void *)i);
	for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
	CHECK(turn == 0, "6000 condition-variable hand-offs between three threads");

	pthread_mutexattr_t ma;
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST);
	pthread_mutex_init(&rmu, &ma);
	for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, die_with_lock, NULL);
	for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
	int r = pthread_mutex_lock(&rmu);
	CHECK(r == EOWNERDEAD, "robust mutex handed on by %d dying owners (%d)", n, r);
}

/* ---- moving between CPUs ---- */
static void *hopper(void *a)
{
	long bad = 0, me = (long)a;
	for (int i = 0; i < 1000; i++) {
		cpu_set_t s;
		unsigned cpu = ~0u;
		CPU_ZERO(&s);
		CPU_SET((i + me) % ncpu, &s);
		if (sched_setaffinity(0, sizeof(s), &s))
			bad++;
		syscall(SYS_getcpu, &cpu, NULL, NULL);
		bad += cpu != (unsigned)((i + me) % ncpu);
	}
	return (void *)bad;
}

static void hops(void)
{
	pthread_t t[MAXT];
	long bad = 0;
	void *r;
	for (long i = 0; i < nthr; i++) pthread_create(&t[i], NULL, hopper, (void *)i);
	for (int i = 0; i < nthr; i++) { pthread_join(t[i], &r); bad += (long)r; }
	CHECK(bad == 0, "%d threads each move between %d CPUs 1000 times (%ld wrong)", nthr, ncpu, bad);
}

/* ---- signals sent across CPUs ---- */
static _Atomic long got;
static void usr1(int s) { (void)s; got++; }
static void *sigtarget(void *a)
{
	(void)a;
	while (!stop)
		;
	return NULL;
}

static void signals(void)
{
	pthread_t t;
	long sent = 0, stuck = 0;
	double worst = 0;
	signal(SIGUSR1, usr1);
	start(&t, 1, sigtarget);
	for (double end = now() + secs / 2; now() < end; sent++) {
		long was = got;
		double t0 = now();
		pthread_kill(t, SIGUSR1);
		while (got == was && now() - t0 < 1)
			if (ncpu == 1) sched_yield();
		if (got == was) stuck++;
		if (now() - t0 > worst) worst = now() - t0;
	}
	finish(&t, 1);
	CHECK(stuck == 0, "signals reach a thread that never enters the kernel: %ld sent, slowest %.0f us", sent, worst * 1e6);
}

/* ---- new code at old addresses and in old pages ---- */
static _Atomic long jbad, jrounds;
static void *jit(void *a)
{
	long id = (long)a;
	int fd = memfd_create("code", 0);
	if (ftruncate(fd, pg)) return NULL;
	for (uint32_t i = 0; !stop; i++) {
		uint32_t want = (i * 7 + id * 4099) & 0xffff;
		/* mov w0, #want; ret -- written by the kernel, as a program
		 * file is; nobody does cache maintenance for us */
		uint32_t code[2] = { 0x52800000 | want << 5, 0xd65f03c0 };
		if (i % 4 == 0) { /* a fresh page now and then */
			close(fd);
			fd = memfd_create("code", 0);
			if (ftruncate(fd, pg)) return NULL;
		}
		if (pwrite(fd, code, 8, 0) != 8) { jbad++; break; }
		uint32_t (*f)(void) = mmap(NULL, pg, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
		if (f() != want) jbad++;
		munmap(f, pg);
		jrounds++;
	}
	close(fd);
	return NULL;
}

static void code(void)
{
	pthread_t t[MAXT];
	jbad = jrounds = 0;
	start(t, nthr, jit);
	for (double end = now() + secs; now() < end; ) usleep(10000);
	finish(t, nthr);
	CHECK(jbad == 0, "newly written code runs as written: %ld pages, %ld stale", (long)jrounds, (long)jbad);
}

/* ---- processes everywhere ---- */
static void processes(void)
{
	int bad = 0, n = 0;
	for (double end = now() + secs; now() < end; ) {
		pid_t c[MAXT];
		for (int i = 0; i < nthr; i++)
			if ((c[i] = fork()) == 0) {
				if (i & 1) execl("/bin/true", "true", (char *)NULL);
				/* exit with threads still running */
				pthread_t t;
				stop = 0;
				pthread_create(&t, NULL, sigtarget, NULL);
				_exit(0);
			}
		for (int i = 0; i < nthr; i++) {
			int st = -1;
			waitpid(c[i], &st, 0);
			bad += st != 0;
			n++;
		}
	}
	CHECK(bad == 0, "%d processes started and ended on all CPUs at once, %d bad", n, bad);
}

int main(int argc, char **argv)
{
	if (argc > 1) secs = atof(argv[1]);
	pg = sysconf(_SC_PAGESIZE);
	ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
	nthr = ncpu < 4 ? 4 : ncpu > MAXT ? MAXT : ncpu;
	printf("%d CPUs, %d threads\n", ncpu, nthr);
	arm_segv();
	parallel();
	race_mprotect();
	race_munmap();
	race_reuse();
	race_copy();
	race_fork();
	locks();
	hops();
	signals();
	code();
	processes();
	DONE();
}

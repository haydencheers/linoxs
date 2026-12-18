// SPDX-License-Identifier: GPL-2.0
/* micro: the cost of single kernel operations, and two controls (compute,
 * memcpy) that should not depend on the kernel at all. Linux only. */
#define _GNU_SOURCE
#include "lib.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int turn;
enum { ROUNDS = 20000 };

static void *pong(void *a)
{
	(void)a;
	for (int i = 0; i < ROUNDS; i++) {
		pthread_mutex_lock(&mu);
		while (!turn)
			pthread_cond_wait(&cv, &mu);
		turn = 0;
		pthread_cond_signal(&cv);
		pthread_mutex_unlock(&mu);
	}
	return NULL;
}

int main(void)
{
	double t;
	int n;

	uint64_t x = 88172645463325252ULL;
	t = now();
	for (n = 0; n < 300000000; n++) {
		x ^= x << 13; x ^= x >> 7; x ^= x << 17;
	}
	metric("control_compute", (now() - t) * 1e3 + (x == 1), "ms", "down");

	size_t len = 256 << 20;
	char *a = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (a == MAP_FAILED)
		die("mmap");
	t = now();
	memset(a, 1, len);
	metric("first_touch_256MiB", (now() - t) * 1e3, "ms", "down");
	t = now();
	for (n = 0; n < 16; n++)
		memcpy(a, a + len / 2, len / 2);
	metric("control_memcpy", 16 * (len / 2) / (now() - t) / 1e9, "GB/s", "up");
	munmap(a, len);

	t = now();
	for (n = 0; n < 300000; n++)
		syscall(SYS_getppid);
	metric("syscall_getppid", (now() - t) / n * 1e9, "ns", "down");
	struct timespec ts;
	t = now();
	for (n = 0; n < 300000; n++)
		clock_gettime(CLOCK_REALTIME, &ts);
	metric("clock_gettime", (now() - t) / n * 1e9, "ns", "down");
	int z = open("/dev/zero", O_RDONLY);
	static char buf[65536];
	t = now();
	for (n = 0; n < 30000; n++)
		if (read(z, buf, sizeof(buf)) < 0)
			die("read");
	metric("read_64KiB_dev_zero", (now() - t) / n * 1e6, "us", "down");
	t = now();
	for (n = 0; n < 10000; n++) {
		char *p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		p[0] = 1;
		munmap(p, 65536);
	}
	metric("mmap_touch_munmap", (now() - t) / n * 1e6, "us", "down");

	pthread_t th;
	t = now();
	pthread_create(&th, NULL, pong, NULL);
	for (n = 0; n < ROUNDS; n++) {
		pthread_mutex_lock(&mu);
		turn = 1;
		pthread_cond_signal(&cv);
		while (turn)
			pthread_cond_wait(&cv, &mu);
		pthread_mutex_unlock(&mu);
	}
	pthread_join(th, NULL);
	metric("thread_ping_pong", (now() - t) / n * 1e6, "us", "down");

	t = now();
	for (n = 0; n < 300; n++) {
		pid_t p = fork();
		if (p == 0)
			_exit(0);
		if (p < 0 || waitpid(p, NULL, 0) < 0)
			die("fork");
	}
	metric("fork_wait", (now() - t) / n * 1e6, "us", "down");
	t = now();
	for (n = 0; n < 60; n++) {
		pid_t p = fork();
		if (p == 0) {
			execl("/bin/true", "true", (char *)NULL);
			_exit(1);
		}
		int st;
		if (p < 0 || waitpid(p, &st, 0) < 0 || st)
			die("exec");
	}
	metric("fork_exec_wait", (now() - t) / n * 1e6, "us", "down");

	int pa[2], pb[2];
	if (pipe(pa) || pipe(pb))
		die("pipe");
	pid_t p = fork();
	if (p < 0)
		die("fork");
	char c = 0;
	if (p == 0) {
		for (n = 0; n < ROUNDS; n++)
			if (read(pa[0], &c, 1) != 1 || write(pb[1], &c, 1) != 1)
				_exit(1);
		_exit(0);
	}
	t = now();
	for (n = 0; n < ROUNDS; n++)
		if (write(pa[1], &c, 1) != 1 || read(pb[0], &c, 1) != 1)
			die("pipe ping-pong");
	metric("pipe_ping_pong", (now() - t) / n * 1e6, "us", "down");
	waitpid(p, NULL, 0);
	return 0;
}

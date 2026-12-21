// SPDX-License-Identifier: GPL-2.0
/* qpreload.so: plan P.8 spike, stage 3. LD_PRELOAD it into a server so that
 * its reads and writes go through the system call queue (LINOXS_QUEUE=1 on
 * the Mac). Without the queue every call takes the ordinary way.
 * QPRELOAD_EPOLL=1 also sends epoll_wait/epoll_pwait.
 *   gcc -O2 -shared -fPIC -o qpreload.so qpreload.c */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

enum { Q_FREE, Q_POSTED, Q_TAKEN, Q_DONE };
struct qline {
	_Atomic uint32_t state;
	uint32_t pad;
	uint64_t cookie, nr, a[6];
	int64_t ret;
} __attribute__((aligned(128)));

static __thread struct qline line;
static __thread int mode;	/* 0 not tried, 1 registered, -1 no queue */
static __thread int busy;	/* a signal handler inside a call: ordinary way */
static int epoll_too;

static void forked(void)
{
	mode = 0;		/* the child is a new task: register again */
}

__attribute__((constructor)) static void init(void)
{
	const char *e = getenv("QPRELOAD_EPOLL");

	epoll_too = e && *e == '1';
	pthread_atfork(NULL, NULL, forked);
}

static int ready(void)
{
	if (mode)
		return mode > 0;
	/* &line may need a call (dynamic TLS): take it before x0 is set. */
	struct qline *volatile at = &line;

	at->cookie = 0x3151534f584e494cULL;
	register long x0 __asm__("x0") = (long)at;
	register long x8 __asm__("x8") = 0x4c51;

	__asm__ volatile("svc 0" : "+r"(x0) : "r"(x8) : "memory");
	mode = x0 ? -1 : 1;
	if (getenv("QPRELOAD_DEBUG")) {
		char m[80];
		int n = snprintf(m, sizeof(m), "qpreload: line %p registered: %ld\n", (void *)at, (long)x0);
		syscall(SYS_write, 2, m, n);
	}
	return mode > 0;
}

static long q6(long nr, long a0, long a1, long a2, long a3, long a4, long a5)
{
	long r;

	if (busy || !ready())
		return syscall(nr, a0, a1, a2, a3, a4, a5);
	busy = 1;
	line.nr = nr;
	line.a[0] = a0; line.a[1] = a1; line.a[2] = a2;
	line.a[3] = a3; line.a[4] = a4; line.a[5] = a5;
	atomic_store_explicit(&line.state, Q_POSTED, memory_order_release);
	for (int i = 0;; i++) {
		if (atomic_load_explicit(&line.state, memory_order_acquire) == Q_DONE) {
			r = line.ret;
			atomic_store_explicit(&line.state, Q_FREE, memory_order_relaxed);
			break;
		}
		if (i == 20000) {
			uint32_t want = Q_POSTED;
			if (atomic_compare_exchange_strong(&line.state, &want, Q_FREE)) {
				busy = 0;
				return syscall(nr, a0, a1, a2, a3, a4, a5);
			}
		}
		__asm__ volatile("yield");
	}
	busy = 0;
	if (r < 0 && r > -4096) {
		errno = (int)-r;
		return -1;
	}
	return r;
}

#define Q(nr, a, b, c) q6(nr, (long)(a), (long)(b), (long)(c), 0, 0, 0)

ssize_t read(int fd, void *b, size_t n) { return Q(SYS_read, fd, b, n); }
ssize_t write(int fd, const void *b, size_t n) { return Q(SYS_write, fd, b, n); }
ssize_t readv(int fd, const struct iovec *v, int n) { return Q(SYS_readv, fd, v, n); }
ssize_t writev(int fd, const struct iovec *v, int n) { return Q(SYS_writev, fd, v, n); }
ssize_t recv(int fd, void *b, size_t n, int f) { return q6(SYS_recvfrom, fd, (long)b, n, f, 0, 0); }
ssize_t send(int fd, const void *b, size_t n, int f) { return q6(SYS_sendto, fd, (long)b, n, f, 0, 0); }
ssize_t recvfrom(int fd, void *b, size_t n, int f, struct sockaddr *a, socklen_t *l)
{ return q6(SYS_recvfrom, fd, (long)b, n, f, (long)a, (long)l); }
ssize_t sendto(int fd, const void *b, size_t n, int f, const struct sockaddr *a, socklen_t l)
{ return q6(SYS_sendto, fd, (long)b, n, f, (long)a, l); }
ssize_t sendmsg(int fd, const struct msghdr *m, int f) { return Q(SYS_sendmsg, fd, m, f); }
ssize_t recvmsg(int fd, struct msghdr *m, int f) { return Q(SYS_recvmsg, fd, m, f); }

int epoll_wait(int ep, struct epoll_event *ev, int n, int t)
{
	if (!epoll_too)
		return syscall(SYS_epoll_pwait, ep, ev, n, t, 0, 8);
	return (int)q6(SYS_epoll_pwait, ep, (long)ev, n, t, 0, 8);
}

int epoll_pwait(int ep, struct epoll_event *ev, int n, int t, const sigset_t *s)
{
	if (!epoll_too || s)
		return syscall(SYS_epoll_pwait, ep, ev, n, t, s, 8);
	return (int)q6(SYS_epoll_pwait, ep, (long)ev, n, t, 0, 8);
}

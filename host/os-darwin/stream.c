// SPDX-License-Identifier: GPL-2.0
/*
 * Host sockets for published TCP ports (kernel os-linoxs/hostport.c): sets
 * of watched fds, and stream operations that its other file calls lack.
 */
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#include "internal.h"
#include <linoxs/hostabi.h>

#define EVSET_BATCH 64
#define CATCH_EINTR(expr) while ((errno = 0, ((expr) < 0)) && (errno == EINTR))

_Static_assert(sizeof(struct linoxs_iov) == sizeof(struct iovec), "iovec");

int os_evset_new(void)
{
	int fd = kqueue();

	return fd < 0 ? NEG_ERRNO() : fd;
}

int os_evset_add(int set, int fd, void *data, int for_write)
{
	struct kevent ev;

	/* EV_CLEAR: an event for each change, as the kernel's IRQs have. To
	 * write that would be one for each piece the peer acknowledges. */
	EV_SET(&ev, fd, for_write ? EVFILT_WRITE : EVFILT_READ,
	       EV_ADD | (for_write ? EV_ONESHOT : EV_CLEAR), 0, 0, data);
	return kevent(set, &ev, 1, NULL, 0, NULL) < 0 ? NEG_ERRNO() : 0;
}

void os_evset_del(int set, int fd)
{
	struct kevent ev[2];

	/* One at a time: an error ends a list. */
	EV_SET(&ev[0], fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
	EV_SET(&ev[1], fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
	kevent(set, &ev[0], 1, NULL, 0, NULL);
	kevent(set, &ev[1], 1, NULL, 0, NULL);
}

int os_evset_next(int set, unsigned long *data, int n)
{
	static const struct timespec zero = { 0, 0 };
	struct kevent ev[EVSET_BATCH];
	int got;

	if (n > EVSET_BATCH)
		n = EVSET_BATCH;
	CATCH_EINTR(got = kevent(set, NULL, 0, ev, n, &zero));
	if (got < 0)
		return NEG_ERRNO();
	for (int i = 0; i < got; i++)
		data[i] = (unsigned long)ev[i].udata |
			  (ev[i].filter == EVFILT_WRITE ? 1 :
			   ev[i].flags & EV_EOF ? 2 : 0);
	return got;
}

int os_stream_accept(int fd)
{
	int new, one = 1;

	CATCH_EINTR(new = accept(fd, NULL, NULL));
	if (new < 0)
		return NEG_ERRNO();
	/* These fail only if the peer is gone already; reading will tell. */
	setsockopt(new, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
	setsockopt(new, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	fcntl(new, F_SETFD, FD_CLOEXEC);
	fcntl(new, F_SETFL, O_RDWR | O_NONBLOCK);
	return new;
}

long os_stream_writev(int fd, const struct linoxs_iov *iov, int n)
{
	ssize_t r;

	CATCH_EINTR(r = writev(fd, (const struct iovec *)iov, n));
	return r < 0 ? NEG_ERRNO() : r;
}

void os_stream_abort(int fd)
{
	struct linger now = { .l_onoff = 1, .l_linger = 0 };

	setsockopt(fd, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
	close(fd);
}

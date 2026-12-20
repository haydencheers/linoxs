// SPDX-License-Identifier: GPL-2.0
/*
 * I/O interrupts: the macOS port of arch/um/os-Linux/irq.c (Copyright (C)
 * 2017 Cambridge Greys Ltd, 2011 - 2014 Cisco Systems, 2000 - 2007 Jeff
 * Dike), with SIGIO raised by a host thread instead of by the host kernel.
 *
 * On Linux, UML registers its fds in an edge-triggered epoll set and asks
 * the host kernel (O_ASYNC + F_SETSIG) to send SIGIO when one becomes ready;
 * the SIGIO handler then drains the set with a zero-timeout epoll_wait.
 * macOS has no F_SETSIG, so:
 *
 *   - the epoll set is a kqueue ("irq kq") holding EVFILT_READ/EVFILT_WRITE
 *     knotes with EV_CLEAR (edge-triggered, like EPOLLET);
 *   - a second kqueue watches the irq kq itself, also with EV_CLEAR, and
 *     one host thread ("irq thread") waits on it. A kqueue fd is readable
 *     while it has pending events, and with EV_CLEAR the watcher fires again
 *     each time a new event is queued, not continuously;
 *   - each time it fires, the irq thread sends SIGIO to CPU 0's thread.
 *     From there on the path is UML's: sig_handler -> sigio_handler ->
 *     os_waiting_for_events_epoll (a zero-timeout kevent on the irq kq).
 *
 * The kernel sees the same opaque event mask as before; here it is just
 * IRQ_READ -> bit 0, IRQ_WRITE -> bit 1.
 */
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/event.h>

#include "internal.h"

#define EV_MASK_READ	1
#define EV_MASK_WRITE	2
/* One at a time: a handler can let the next SIGIO in (softirqs run with
 * interrupts on), which fetches events here too. It would overwrite those that
 * are still to be handled, and with EV_CLEAR they never come again. */
#define MAX_EVENTS	1

static int irq_kq = -1;		/* the kernel's "epoll" set */
static int watch_kq = -1;	/* watched by the irq thread */
/* Per thread: a CPU other than 0 may replay a deferred SIGIO. */
static _Thread_local struct kevent events[MAX_EVENTS];

int os_event_mask(int irq_type)
{
	if (irq_type == IRQ_READ)
		return EV_MASK_READ;
	if (irq_type == IRQ_WRITE)
		return EV_MASK_WRITE;
	return 0;
}

static void *irq_thread(void *unused)
{
	struct kevent ev;

	(void)unused;
	for (;;) {
		int n = kevent(watch_kq, NULL, 0, &ev, 1, NULL);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			perror("linoxs: irq thread kevent");
			return NULL;
		}
		if (n == 1)
			linoxs_cpu_signal(0, SIGIO);
	}
}

/* Called once by the host's main, before the kernel runs. */
int linoxs_irq_init(void)
{
	pthread_t th;
	sigset_t all, old;
	int err;

	watch_kq = kqueue();
	if (watch_kq < 0)
		return NEG_ERRNO();
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	err = pthread_create(&th, NULL, irq_thread, NULL);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	if (err)
		return -linoxs_errno(err);
	pthread_detach(th);
	return 0;
}

int os_setup_epoll(void)
{
	struct kevent ev;

	irq_kq = kqueue();
	if (irq_kq < 0)
		return NEG_ERRNO();
	EV_SET(&ev, irq_kq, EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, NULL);
	if (watch_kq >= 0 && kevent(watch_kq, &ev, 1, NULL, 0, NULL) < 0) {
		int err = NEG_ERRNO();
		close(irq_kq);
		irq_kq = -1;
		return err;
	}
	return irq_kq;
}

int os_waiting_for_events_epoll(void)
{
	static const struct timespec zero = { 0, 0 };
	int n = kevent(irq_kq, NULL, 0, events, MAX_EVENTS, &zero);

	if (n < 0) {
		int err = NEG_ERRNO();
		if (errno != EINTR)
			fprintf(stderr, "linoxs: os_waiting_for_events: "
				"kevent: %s\n", strerror(errno));
		return err;
	}
	return n;
}

void *os_epoll_get_data_pointer(int index)
{
	return events[index].udata;
}

int os_epoll_triggered(int index, int mask)
{
	const struct kevent *ev = &events[index];
	int got = 0;

	if (ev->filter == EVFILT_READ)
		got = EV_MASK_READ;
	else if (ev->filter == EVFILT_WRITE)
		got = EV_MASK_WRITE;
	/* EPOLLERR/EPOLLHUP were part of the read mask on Linux. */
	if (ev->flags & (EV_EOF | EV_ERROR))
		got |= EV_MASK_READ;
	return got & mask;
}

/* Make the fd's knotes match mask: add the wanted filters, delete the rest.
 * A missing knote on delete is not an error (epoll_ctl DEL is used as
 * "I/O off" on fds that may not be registered). */
static int set_filters(int fd, int mask, void *data)
{
	struct kevent ch[2];
	int n = 0, err = 0;

	if (mask & EV_MASK_READ)
		EV_SET(&ch[n++], fd, EVFILT_READ, EV_ADD | EV_CLEAR | EV_ENABLE,
		       0, 0, data);
	if (mask & EV_MASK_WRITE)
		EV_SET(&ch[n++], fd, EVFILT_WRITE, EV_ADD | EV_CLEAR | EV_ENABLE,
		       0, 0, data);
	if (n && kevent(irq_kq, ch, n, NULL, 0, NULL) < 0)
		err = NEG_ERRNO();

	n = 0;
	if (!(mask & EV_MASK_READ))
		EV_SET(&ch[n++], fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
	if (!(mask & EV_MASK_WRITE))
		EV_SET(&ch[n++], fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
	for (int i = 0; i < n; i++)
		kevent(irq_kq, &ch[i], 1, NULL, 0, NULL);	/* ENOENT is fine */
	return err;
}

int os_add_epoll_fd(int events_mask, int fd, void *data)
{
	/* kqueue refuses some fds epoll would take (/dev/null: EINVAL);
	 * the caller decides what that means, as with epoll's EPERM. */
	return set_filters(fd, events_mask, data);
}

int os_mod_epoll_fd(int events_mask, int fd, void *data)
{
	return set_filters(fd, events_mask, data);
}

int os_del_epoll_fd(int fd)
{
	return set_filters(fd, 0, NULL);
}

void os_set_ioignore(void)
{
	signal(SIGIO, SIG_IGN);
}

void os_close_epoll_fd(void)
{
	/* Closing the irq kq also drops the watcher's knote on it. */
	if (irq_kq >= 0)
		close(irq_kq);
	irq_kq = -1;
}

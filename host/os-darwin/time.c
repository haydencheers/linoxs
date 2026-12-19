// SPDX-License-Identifier: GPL-2.0
/*
 * Clocks, the timer interrupt and idle: the macOS port of
 * arch/um/os-Linux/time.c (Copyright (C) 2015 Anton Ivanov, 2015 Thomas
 * Meyer, 2012-2014 Cisco Systems, 2000 - 2007 Jeff Dike).
 *
 * Linux UML uses a POSIX timer (timer_create with SIGEV_THREAD_ID) per CPU.
 * macOS has no timer_create. Here one host thread waits on a kqueue that
 * holds one timer per CPU and sends SIGALRM to that CPU's thread. (The
 * obvious alternative, setitimer, is one timer for the whole process, with a
 * resolution of a microsecond and macOS's usual slack.)
 *
 * The monotonic clock is CLOCK_UPTIME_RAW: macOS's CLOCK_MONOTONIC keeps
 * counting while the machine sleeps, Linux's does not.
 *
 * Idle needs no signalfd: it blocks the IRQ signals, checks for work, and
 * sigsuspends with them unblocked, so a signal arriving between the check
 * and the sleep is not lost.
 */
#include <signal.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/event.h>
#include <pthread/qos.h>
#include <mach/mach_time.h>

#include "internal.h"


long long os_persistent_clock_emulation(void)
{
	return (long long)clock_gettime_nsec_np(CLOCK_REALTIME);
}

long long os_nsecs(void)
{
	return (long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

/*
 * The kernel's clocksource, and what programs read as CNTVCT_EL0: the vCPU
 * runs with a virtual timer offset of 0 (vm.c), which Hypervisor.framework
 * documents as CNTVCT_EL0 = mach_absolute_time().
 */
unsigned long long os_counter(void)
{
	return mach_absolute_time();
}

unsigned long long os_counter_hz(void)
{
	mach_timebase_info_data_t tb;

	mach_timebase_info(&tb);
	return NSEC_PER_SEC * tb.denom / tb.numer;
}

static int timer_kq = -1;

static void *timer_thread(void *unused)
{
	struct kevent ev[LINOXS_MAX_CPUS];

	(void)unused;
	pthread_setname_np("linoxs timers");
	for (;;) {
		int n = kevent(timer_kq, NULL, 0, ev, LINOXS_MAX_CPUS, NULL);

		if (n < 0 && errno != EINTR) {
			perror("linoxs: timer thread kevent");
			return NULL;
		}
		for (int i = 0; i < n; i++)
			pthread_kill(linoxs_cpu_threads[ev[i].ident], SIGALRM);
	}
}

static void timer_start(void)
{
	pthread_attr_t at;
	pthread_t th;
	sigset_t all, old;

	timer_kq = kqueue();
	if (timer_kq < 0)
		return;
	pthread_attr_init(&at);
	pthread_attr_set_qos_class_np(&at, QOS_CLASS_USER_INTERACTIVE, 0);
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	if (pthread_create(&th, &at, timer_thread, NULL) == 0) {
		pthread_detach(th);
	} else {
		close(timer_kq);
		timer_kq = -1;
	}
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	pthread_attr_destroy(&at);
}

int os_timer_create(void)
{
	static pthread_once_t once = PTHREAD_ONCE_INIT;

	pthread_once(&once, timer_start);
	return timer_kq < 0 ? -LINUX_ENOMEM : 0;
}

static int timer_arm(int cpu, unsigned long long nsecs, int flags)
{
	struct kevent ev;

	/* NOTE_CRITICAL: no slack. Setting a timer again replaces it. */
	EV_SET(&ev, cpu, EVFILT_TIMER, EV_ADD | flags,
	       NOTE_NSECONDS | NOTE_CRITICAL, nsecs ? (intptr_t)nsecs : 1, NULL);
	return kevent(timer_kq, &ev, 1, NULL, 0, NULL) < 0 ? NEG_ERRNO() : 0;
}

int os_timer_set_interval(int cpu, unsigned long long nsecs)
{
	return timer_arm(cpu, nsecs, 0);
}

int os_timer_one_shot(int cpu, unsigned long long nsecs)
{
	return timer_arm(cpu, nsecs, EV_ONESHOT);
}

void os_timer_disable(int cpu)
{
	struct kevent ev;

	EV_SET(&ev, cpu, EVFILT_TIMER, EV_DELETE, 0, 0, NULL);
	kevent(timer_kq, &ev, 1, NULL, 0, NULL);	/* ENOENT: not running */
}

void os_idle_prepare(void)
{
}

/* Called with interrupts (the soft flag) off. */
void os_idle_sleep(void)
{
	sigset_t block, old, wait;
	unsigned long long t0;

	if (linoxs_up->uml_need_resched() || linoxs_signals_pending() ||
	    linoxs_idle_spin())
		return;

	sigemptyset(&block);
	sigaddset(&block, SIGALRM);
	sigaddset(&block, SIGIO);
	sigaddset(&block, SIGWINCH);
	sigaddset(&block, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &block, &old);

	if (!linoxs_up->uml_need_resched() && !linoxs_signals_pending()) {
		/* Wait with the mask this CPU normally has: only CPU 0
		 * listens to I/O. */
		wait = old;
		sigdelset(&wait, SIGALRM);
		t0 = mach_absolute_time();
		sigsuspend(&wait);
		linoxs_idle_slept(mach_absolute_time() - t0);
	}

	pthread_sigmask(SIG_SETMASK, &old, NULL);
}

// SPDX-License-Identifier: GPL-2.0
/*
 * Clocks, the timer interrupt and idle: the macOS port of
 * arch/um/os-Linux/time.c (Copyright (C) 2015 Anton Ivanov, 2015 Thomas
 * Meyer, 2012-2014 Cisco Systems, 2000 - 2007 Jeff Dike).
 *
 * Linux UML uses a POSIX timer (timer_create with SIGEV_THREAD_ID) per CPU.
 * macOS has no timer_create; with one CPU, setitimer(ITIMER_REAL) gives the
 * same thing: SIGALRM to the process, which only the kernel's thread leaves
 * unblocked (signal.c). Its resolution is a microsecond.
 *
 * The monotonic clock is CLOCK_UPTIME_RAW: macOS's CLOCK_MONOTONIC keeps
 * counting while the machine sleeps, Linux's does not.
 *
 * Idle no longer needs signalfd (it was only there for the SMP IPI signal):
 * it blocks the IRQ signals, checks for work, and sigsuspends with them
 * unblocked, so a signal arriving between the check and the sleep is not
 * lost.
 */
#include <signal.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include <mach/mach_time.h>

#include "internal.h"

#define NSEC_PER_SEC 1000000000ULL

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

static struct timeval tv_of(unsigned long long nsecs)
{
	/* Round up: a zero it_value would disarm the timer. */
	unsigned long long usecs = (nsecs + 999) / 1000;

	if (usecs == 0)
		usecs = 1;
	return (struct timeval) {
		.tv_sec = (time_t)(usecs / 1000000),
		.tv_usec = (suseconds_t)(usecs % 1000000),
	};
}

int os_timer_create(void)
{
	return 0;
}

int os_timer_set_interval(int cpu, unsigned long long nsecs)
{
	struct itimerval it;

	(void)cpu;
	it.it_value = tv_of(nsecs);
	it.it_interval = it.it_value;
	return setitimer(ITIMER_REAL, &it, NULL) < 0 ? NEG_ERRNO() : 0;
}

int os_timer_one_shot(int cpu, unsigned long long nsecs)
{
	struct itimerval it = { 0 };

	(void)cpu;
	it.it_value = tv_of(nsecs);
	setitimer(ITIMER_REAL, &it, NULL);
	return 0;
}

void os_timer_disable(int cpu)
{
	struct itimerval it;

	(void)cpu;
	memset(&it, 0, sizeof(it));
	setitimer(ITIMER_REAL, &it, NULL);
}

void os_idle_prepare(void)
{
}

/* Called with interrupts (the soft flag) off. */
void os_idle_sleep(void)
{
	sigset_t block, old, wait;

	sigemptyset(&block);
	sigaddset(&block, SIGALRM);
	sigaddset(&block, SIGIO);
	sigaddset(&block, SIGWINCH);
	pthread_sigmask(SIG_BLOCK, &block, &old);

	if (!linoxs_up->uml_need_resched() && !linoxs_signals_pending()) {
		wait = old;
		sigdelset(&wait, SIGALRM);
		sigdelset(&wait, SIGIO);
		sigdelset(&wait, SIGWINCH);
		sigsuspend(&wait);
	}

	pthread_sigmask(SIG_SETMASK, &old, NULL);
}

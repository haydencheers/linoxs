// SPDX-License-Identifier: GPL-2.0
/*
 * Several CPUs (decision 0009): each Linux CPU is one host thread. The macOS
 * port of arch/um/os-Linux/smp.c (Copyright (C) 2025 Ant Group, Tiwei Bie).
 *
 * An IPI there is pthread_sigqueue with the vector as the signal's value.
 * macOS has no such call, so the vectors are bits in a pending word per CPU
 * and SIGUSR2 only says "look at your word". One signal covers every vector
 * set before the target looks.
 */
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <mach/mach_time.h>

#include "internal.h"

static mach_port_t cpu_ports[LINOXS_MAX_CPUS];
_Thread_local int linoxs_this_cpu = -1;

static struct {
	_Atomic unsigned int pending;
	_Atomic int polling;	/* idle and watching `pending`: no signal needed */
	unsigned long long window;	/* how long to watch, in counter ticks */
} __attribute__((aligned(128))) ipi[LINOXS_MAX_CPUS];

static struct linoxs_cpu cpus[LINOXS_MAX_CPUS] __attribute__((aligned(128)));

/*
 * The kernel asks for its CPU number (it is how `current` is found) and turns
 * interrupts off and on constantly, so it does that without a call: a pthread
 * key's value is at TPIDRRO_EL0 + key * 8, and ours is the address of the
 * CPU's struct linoxs_cpu. That layout is not documented by Apple; Go's
 * runtime relies on it too. Checked here at start.
 */
pthread_key_t linoxs_cpu_key;

unsigned long os_cpu_tsd_offset(void)
{
	return linoxs_cpu_key * sizeof(void *);
}

static void set_this_cpu(int cpu)
{
	linoxs_this_cpu = cpu;	/* allocates this thread's thread-locals */
	cpu_ports[cpu] = pthread_mach_thread_np(pthread_self());
	cpus[cpu].cpu = cpu;
	pthread_setspecific(linoxs_cpu_key, &cpus[cpu]);
	linoxs_signals_thread_init();
}

void linoxs_smp_init(void)
{
	if (pthread_key_create(&linoxs_cpu_key, NULL)) {
		fprintf(stderr, "linoxs: no pthread key left\n");
		exit(1);
	}
	set_this_cpu(0);
	if (linoxs_me() != &cpus[0]) {
		fprintf(stderr, "linoxs: this macOS lays out thread data in a "
			"way linoxs does not know; please update linoxs\n");
		exit(1);
	}
}

/* Kernel code on a thread that is no CPU (a driver's helper) sees CPU 0's
 * number and data, as it would on UML with Linux underneath, but has its own
 * interrupt flag. */
void linoxs_helper_thread_init(void)
{
	static _Thread_local struct linoxs_cpu c;

	c.pcpu_offset = cpus[0].pcpu_offset;
	pthread_setspecific(linoxs_cpu_key, &c);
}

void os_init_smp(void)
{
	set_handler(LINUX_SIGUSR2);
}

struct start {
	int cpu;
	sigset_t mask;
};

static void *cpu_thread(void *arg)
{
	struct start *s = arg;

	set_this_cpu(s->cpu);
	linoxs_up->uml_start_secondary(s);
	return NULL;
}

int os_start_cpu_thread(int cpu)
{
	struct start *s;
	pthread_t th;
	sigset_t all, old;
	int err;

	if (cpu <= 0 || cpu >= LINOXS_MAX_CPUS)
		return -LINUX_EINVAL;
	s = malloc(sizeof(*s));
	if (!s)
		return -LINUX_ENOMEM;
	s->cpu = cpu;
	/* What the new CPU will listen to: its timer, IPIs, and its own
	 * faults. Device interrupts and host signals stay with CPU 0. */
	sigfillset(&s->mask);
	sigdelset(&s->mask, SIGALRM);
	sigdelset(&s->mask, SIGUSR2);
	sigdelset(&s->mask, SIGSEGV);
	sigdelset(&s->mask, SIGBUS);
	sigdelset(&s->mask, SIGILL);
	sigdelset(&s->mask, SIGFPE);
	sigdelset(&s->mask, SIGTRAP);
	sigdelset(&s->mask, SIGABRT);

	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	err = pthread_create(&th, NULL, cpu_thread, s);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	if (err) {
		free(s);
		return -linoxs_errno(err);
	}
	pthread_detach(th);
	return 0;
}

/* The new CPU is set up: continue as its idle task, on that task's stack. */
void os_start_secondary(void *arg, void *switch_buf)
{
	struct start *s = arg;
	sigset_t mask = s->mask;

	free(s);
	pthread_sigmask(SIG_SETMASK, &mask, NULL);
	linoxs_up->kernel_longjmp(switch_buf, 1);
	abort();
}

/*
 * pthread_kill, safe in a signal handler. macOS's own is not, though POSIX
 * says so: it takes a lock, and if a signal interrupts it there and the
 * handler calls it too (an IPI from the timer tick), macOS kills the process.
 * This is the system call below it, which takes none. Not in a header;
 * libSystem exports it. (docs/upstream-bugs.md, 13.)
 */
extern int __pthread_kill(mach_port_t thread, int sig);

void linoxs_cpu_signal(int cpu, int sig)
{
	__pthread_kill(cpu_ports[cpu], sig);
}

int os_send_ipi(int cpu, int vector)
{
	if (cpu < 0 || cpu >= LINOXS_MAX_CPUS)
		return -LINUX_EINVAL;
	/* Already pending bits have a signal under way, or a CPU looking. */
	if (atomic_fetch_or(&ipi[cpu].pending, 1u << vector) == 0 &&
	    !atomic_load(&ipi[cpu].polling))
		linoxs_cpu_signal(cpu, SIGUSR2);
	return 0;
}

/*
 * Idle, interrupts off. Waking a sleeping thread takes macOS several
 * microseconds on either side; two threads that hand work to each other pay
 * that every time. So watch for an IPI a little before sleeping, for as long
 * as that has been paying off lately (as Linux's haltpoll does for guests).
 */
#define WINDOW_MAX	(50 * 24)	/* 50 us at 24 MHz */
#define WINDOW_MIN	(5 * 24)

int linoxs_idle_spin(void)
{
	const int cpu = linoxs_this_cpu;
	struct linoxs_cpu *me = linoxs_me();
	unsigned long long end;
	int hit = 0;

	if (ipi[cpu].window) {
		atomic_store(&ipi[cpu].polling, 1);
		end = mach_absolute_time() + ipi[cpu].window;
		do {
			if (atomic_load_explicit(&ipi[cpu].pending,
						 memory_order_relaxed) ||
			    *(volatile unsigned int *)&me->irqs_pending) {
				hit = 1;
				break;
			}
			__builtin_arm_yield();
		} while (mach_absolute_time() < end);
		atomic_store(&ipi[cpu].polling, 0);
	}
	/* Whoever set a bit while we polled sent no signal. */
	if (atomic_load(&ipi[cpu].pending)) {
		linoxs_ipi_pending();
		hit = 1;
	}
	return hit;
}

void linoxs_idle_slept(unsigned long long ticks)
{
	unsigned long long *w = &ipi[linoxs_this_cpu].window;

	if (ticks < WINDOW_MAX)		/* watching longer would have paid */
		*w = *w ? (*w * 2 > WINDOW_MAX ? WINDOW_MAX : *w * 2) : WINDOW_MIN;
	else if (*w)
		*w = *w / 2 < WINDOW_MIN ? 0 : *w / 2;
}

/* Interrupts off, on the target CPU (signal.c). */
void linoxs_run_ipis(void)
{
	unsigned int v = atomic_exchange(&ipi[linoxs_this_cpu].pending, 0);

	while (v) {
		int vector = __builtin_ctz(v);

		v &= v - 1;
		linoxs_up->uml_ipi_handler(vector);
	}
}

void os_cpu_park(void)
{
	sigset_t all;

	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, NULL);
	for (;;)
		pause();
}

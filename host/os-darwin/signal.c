// SPDX-License-Identifier: GPL-2.0
/*
 * Signals as interrupts: the macOS port of arch/um/os-Linux/signal.c
 * (Copyright (C) 2015 Anton Ivanov, 2015 Thomas Meyer, 2004 PathScale,
 * 2004 - 2007 Jeff Dike).
 *
 * The model is UML's, unchanged: host signals are the kernel's interrupts
 * (SIGALRM timer, SIGIO I/O, SIGWINCH console), "interrupts off" is a
 * per-thread flag rather than a signal mask, and a signal that arrives while
 * the flag is clear is recorded in signals_pending and replayed by
 * unblock_signals(). What is new for macOS:
 *
 *  - Signal numbers differ (SIGIO is 23 on Darwin, 29 on Linux, ...). The
 *    kernel always speaks Linux numbers; this file translates at the edge.
 *  - Each CPU is a thread (smp.c). Signals the host raises itself go to one
 *    CPU with pthread_kill: the timer (SIGALRM) and IPIs (SIGUSR2) to the CPU
 *    they are for, I/O (SIGIO) to CPU 0. Threads that are no CPU block the
 *    IRQ signals.
 *  - The kernel receives a struct linoxs_sigctx instead of an mcontext_t
 *    (decision 0003) and its pc is written back on return.
 *  - A kernel-mode SIGSEGV is fatal for now: segv_handler is part of the
 *    userspace backend and is not in the upcall table until M3.
 *  - No time-travel mode (CONFIG_UML_TIME_TRAVEL_SUPPORT=n), so the "hard"
 *    blocking calls are no-ops.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ucontext.h>

#include "internal.h"

static void winch_poke(void);

/* ---- signal numbers ---- */

static const struct { int lnx, dwn; } sigmap[] = {
	{ 1, SIGHUP }, { 2, SIGINT }, { 3, SIGQUIT }, { 4, SIGILL },
	{ 5, SIGTRAP }, { 6, SIGABRT }, { 7, SIGBUS }, { 8, SIGFPE },
	{ 9, SIGKILL }, { 10, SIGUSR1 }, { 11, SIGSEGV }, { 12, SIGUSR2 },
	{ 13, SIGPIPE }, { 14, SIGALRM }, { 15, SIGTERM }, { 17, SIGCHLD },
	{ 18, SIGCONT }, { 19, SIGSTOP }, { 20, SIGTSTP }, { 21, SIGTTIN },
	{ 22, SIGTTOU }, { 23, SIGURG }, { 24, SIGXCPU }, { 25, SIGXFSZ },
	{ 26, SIGVTALRM }, { 27, SIGPROF }, { 28, SIGWINCH }, { 29, SIGIO },
	{ 31, SIGSYS },
};

int linoxs_sig_to_darwin(int linux_sig)
{
	for (unsigned i = 0; i < sizeof(sigmap) / sizeof(sigmap[0]); i++)
		if (sigmap[i].lnx == linux_sig)
			return sigmap[i].dwn;
	return 0;
}

int linoxs_sig_from_darwin(int darwin_sig)
{
	for (unsigned i = 0; i < sizeof(sigmap) / sizeof(sigmap[0]); i++)
		if (sigmap[i].dwn == darwin_sig)
			return sigmap[i].lnx;
	return 0;
}

/* ---- contexts ---- */

/* struct uml_pt_regs ends in fp[], sized at run time (host_fp_size: the
 * 528-byte FPSIMD state). Nothing in kernel mode reads it, but leave room. */
union pt_regs_buf {
	struct uml_pt_regs r;
	char space[sizeof(struct uml_pt_regs) + 1024];
};

static void regs_from_uc(struct uml_pt_regs *r, const ucontext_t *uc)
{
	const struct __darwin_arm_thread_state64 *ss = &uc->uc_mcontext->__ss;

	for (int i = 0; i < 29; i++)
		r->gp[i] = ss->__x[i];
	r->gp[HOST_X29] = ss->__fp;
	r->gp[HOST_X30] = ss->__lr;
	r->gp[HOST_SP] = ss->__sp;
	r->gp[HOST_PC] = ss->__pc;
	r->gp[HOST_PSTATE] = ss->__cpsr;
	r->gp[HOST_ORIG_X0] = ss->__x[0];
	r->faultinfo.addr = uc->uc_mcontext->__es.__far;
	r->faultinfo.esr = uc->uc_mcontext->__es.__esr;
	r->faultinfo.is_write = (uc->uc_mcontext->__es.__esr >> 6) & 1; /* WnR */
}

static void sigctx_from_uc(struct linoxs_sigctx *c, const ucontext_t *uc)
{
	const struct __darwin_arm_thread_state64 *ss = &uc->uc_mcontext->__ss;

	memset(c, 0, sizeof(*c));
	c->pc = ss->__pc;
	c->sp = ss->__sp;
	c->fault_addr = uc->uc_mcontext->__es.__far;
	c->esr = uc->uc_mcontext->__es.__esr;
	for (int i = 0; i < 29; i++)
		c->regs[i] = ss->__x[i];
	c->regs[29] = ss->__fp;
	c->regs[30] = ss->__lr;
	c->pstate = ss->__cpsr;
}

static void siginfo_from_darwin(struct linux_siginfo *l, int sig,
				const siginfo_t *si)
{
	memset(l, 0, sizeof(*l));
	l->si_signo = sig;
	if (si) {
		l->si_errno = si->si_errno;
		l->_sifields.si_addr = si->si_addr;
	}
}

/* ---- interrupt state (per thread, as in UML) ---- */

#define SIGIO_MASK	(1 << 0)
#define SIGALRM_MASK	(1 << 1)
#define SIGCHLD_MASK	(1 << 2)
#define SIGIPI_MASK	(1 << 3)

/* Shared with the kernel, which changes them itself (its asm/irqflags.h). */
#define signals_enabled	(*(volatile int *)&linoxs_me()->irqs_on)
#define signals_pending	(*(volatile unsigned int *)&linoxs_me()->irqs_pending)
static _Thread_local unsigned int signals_active;

/* Darwin allocates a thread's thread-locals on first use: not first in a
 * signal handler. */
void linoxs_signals_thread_init(void)
{
	signals_active = 0;
}

void linoxs_ipi_pending(void)
{
	signals_pending |= SIGIPI_MASK;
}

int linoxs_timer_alarm_pending(void)
{
	return !!(signals_pending & SIGALRM_MASK);
}

int linoxs_signals_pending(void)
{
	return signals_pending != 0;
}

#define barrier() __asm__ __volatile__("" ::: "memory")

typedef void (*kernel_handler)(int, struct siginfo *, struct uml_pt_regs *,
			       void *);

static kernel_handler handler_for(int sig)
{
	switch (sig) {
	case LINUX_SIGTRAP:
	case LINUX_SIGFPE:
	case LINUX_SIGILL:
	case LINUX_SIGBUS:
		return linoxs_up->relay_signal;
	case LINUX_SIGWINCH:
		return linoxs_up->winch;
	case LINUX_SIGIO:
		return linoxs_up->sigio_handler;
	case LINUX_SIGCHLD:
		return linoxs_up->sigchld_handler;
	}
	return NULL;
}

static void sig_handler_common(int sig, const siginfo_t *si, ucontext_t *uc)
{
	union pt_regs_buf rb;
	struct linux_siginfo lsi;
	struct linoxs_sigctx ctx;
	kernel_handler h = handler_for(sig);

	memset(&rb.r, 0, sizeof(rb.r));
	rb.r.is_user = 0;
	if (uc && sig != LINUX_SIGIO)
		regs_from_uc(&rb.r, uc);
	siginfo_from_darwin(&lsi, sig, si);
	if (uc)
		sigctx_from_uc(&ctx, uc);

	/* enable signals if sig isn't an IRQ signal */
	if (sig != LINUX_SIGIO && sig != LINUX_SIGWINCH && sig != LINUX_SIGCHLD)
		linoxs_up->unblock_signals_trace();

	if (h)
		h(sig, (struct siginfo *)&lsi, &rb.r, uc ? &ctx : NULL);

	if (uc)
		uc->uc_mcontext->__ss.__pc = ctx.pc;
}

static void sig_handler(int sig, const siginfo_t *si, ucontext_t *uc)
{
	int enabled = signals_enabled;

	if (!enabled && sig == LINUX_SIGIO) {
		signals_pending |= SIGIO_MASK;
		return;
	}
	if (!enabled && sig == LINUX_SIGCHLD) {
		signals_pending |= SIGCHLD_MASK;
		return;
	}

	linoxs_up->block_signals_trace();
	sig_handler_common(sig, si, uc);
	um_set_signals_trace(enabled);
}

/*
 * A tick that arrives while the vCPU runs a Linux process is a user tick:
 * the kernel charges it by user_mode(regs) (times(), getrusage,
 * ITIMER_VIRTUAL/PROF, CPU-time clocks). Upstream UML always reports
 * kernel mode. A deferred tick keeps what it was when it arrived.
 */
static _Thread_local int pending_alarm_user;

static void timer_real_alarm_handler(ucontext_t *uc, int user)
{
	union pt_regs_buf rb;

	memset(&rb.r, 0, sizeof(rb.r));
	if (uc)
		regs_from_uc(&rb.r, uc);
	rb.r.is_user = user;
	linoxs_up->timer_handler(LINUX_SIGALRM, NULL, &rb.r);
}

static void timer_alarm_handler(ucontext_t *uc)
{
	int enabled = signals_enabled;
	int user = uc && linoxs_vm_in_guest();

	if (!enabled) {
		signals_pending |= SIGALRM_MASK;
		pending_alarm_user |= user;
		return;
	}

	linoxs_up->block_signals_trace();
	signals_active |= SIGALRM_MASK;
	timer_real_alarm_handler(uc, user);
	signals_active &= ~SIGALRM_MASK;
	um_set_signals_trace(enabled);
}

static void ipi_handler(void)
{
	int enabled = signals_enabled;

	if (!enabled) {
		signals_pending |= SIGIPI_MASK;
		return;
	}
	linoxs_up->block_signals_trace();
	linoxs_run_ipis();
	um_set_signals_trace(enabled);
}

void deliver_alarm(void)
{
	timer_alarm_handler(NULL);
}

/* Fatal until the HVF backend brings segv_handler into the upcall table
 * (M3). In kernel mode with no user processes it can only be a bug. */
static void kernel_segv(int dsig, const siginfo_t *si, const ucontext_t *uc)
{
	char msg[256];
	const struct __darwin_arm_thread_state64 *ss = &uc->uc_mcontext->__ss;
	unsigned long base = linoxs_image.base;

	snprintf(msg, sizeof(msg),
		 "linoxs: kernel-mode %s at pc 0x%llx (image+0x%llx), "
		 "lr 0x%llx (image+0x%llx), addr %p, esr 0x%x\n",
		 dsig == SIGSEGV ? "SIGSEGV" : "SIGBUS", ss->__pc,
		 ss->__pc - base, ss->__lr, ss->__lr - base, si->si_addr,
		 uc->uc_mcontext->__es.__esr);
	write(2, msg, strlen(msg));
	os_dump_core();
}

static void hard_handler(int dsig, siginfo_t *si, void *p)
{
	ucontext_t *uc = p;
	int save_errno = errno;
	int sig = linoxs_sig_from_darwin(dsig);

	/*
	 * Interrupt signals belong to the CPUs' threads, whose interrupt
	 * state (signals_enabled, signals_pending) is thread-local. Threads
	 * we create block them, but threads the system creates need not:
	 * Hypervisor.framework's virtual-clock thread inherits the mask of
	 * the thread that called hv_vm_create. A process-directed SIGALRM
	 * that lands on such a thread is passed on, not lost.
	 */
	if (linoxs_this_cpu < 0 &&
	    (sig == LINUX_SIGALRM || sig == LINUX_SIGIO || sig == LINUX_SIGWINCH)) {
		pthread_kill(linoxs_cpu_threads[0], dsig);
		errno = save_errno;
		return;
	}

	if (sig == LINUX_SIGWINCH)
		winch_poke();

	/* An interrupt for the kernel while a Linux process runs on the
	 * vCPU: the handler runs here, inside hv_vcpu_run, but the guest
	 * would keep running afterwards; make hv_vcpu_run return so
	 * userspace() reaches interrupt_end (spikes/m3-probes). */
	if (sig == LINUX_SIGALRM || sig == LINUX_SIGIO ||
	    sig == LINUX_SIGWINCH || sig == LINUX_SIGUSR2)
		linoxs_vm_kick();

	switch (sig) {
	case LINUX_SIGSEGV:
	case LINUX_SIGBUS:
		/* Darwin reports a protection fault (KERN_PROTECTION_FAILURE)
		 * as SIGBUS where Linux says SIGSEGV: both are memory faults. */
		kernel_segv(dsig, si, uc);
		break;
	case LINUX_SIGALRM:
		timer_alarm_handler(uc);
		break;
	case LINUX_SIGUSR2:
		ipi_handler();
		break;
	case LINUX_SIGUSR1:
		linoxs_up->uml_pm_wake();
		break;
	default:
		sig_handler(sig, si, uc);
		break;
	}
	errno = save_errno;
}

static void irq_signal_set(sigset_t *set)
{
	sigemptyset(set);
	sigaddset(set, SIGIO);
	sigaddset(set, SIGWINCH);
	sigaddset(set, SIGALRM);
	sigaddset(set, SIGUSR2);
}

void linoxs_block_irq_signals_this_thread(void)
{
	sigset_t set;

	irq_signal_set(&set);
	sigaddset(&set, SIGCHLD);
	sigaddset(&set, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &set, NULL);
}

static void panic_errno(const char *what)
{
	char msg[128];

	snprintf(msg, sizeof(msg), "%s - errno = %d", what, errno);
	linoxs_up->panic_str(msg);
}

void set_handler(int sig)
{
	struct sigaction action = { 0 };
	int dsig = linoxs_sig_to_darwin(sig);
	int flags = SA_SIGINFO | SA_ONSTACK;
	sigset_t one;

	if (!dsig)
		return;
	action.sa_sigaction = hard_handler;
	irq_signal_set(&action.sa_mask);
	if (dsig == SIGSEGV)
		flags |= SA_NODEFER;
	if (sigismember(&action.sa_mask, dsig))
		flags |= SA_RESTART;	/* an irq signal */
	action.sa_flags = flags;
	if (sigaction(dsig, &action, NULL) < 0)
		panic_errno("sigaction failed");

	sigemptyset(&one);
	sigaddset(&one, dsig);
	if (pthread_sigmask(SIG_UNBLOCK, &one, NULL) != 0)
		panic_errno("sigprocmask failed");
}

void timer_set_signal_handler(void)
{
	set_handler(LINUX_SIGALRM);
}

void register_pm_wake_signal(void)
{
	set_handler(LINUX_SIGUSR1);
}

void set_sigstack(void *sig_stack, int size)
{
	stack_t stack = { .ss_flags = 0, .ss_sp = sig_stack, .ss_size = size };

	if (sigaltstack(&stack, NULL) != 0)
		panic_errno("enabling signal stack failed");
}

static int host_sig_fatal_set(void);

void init_new_thread_signals(void)
{
	set_handler(LINUX_SIGSEGV);
	set_handler(LINUX_SIGTRAP);
	set_handler(LINUX_SIGFPE);
	set_handler(LINUX_SIGILL);
	set_handler(LINUX_SIGBUS);
	/* os-Linux ignores SIGHUP here; under linoxs main has already given
	 * it to the guest (linoxs_host_signals_init), so leave that be. */
	if (!host_sig_fatal_set())
		signal(SIGHUP, SIG_IGN);
	set_handler(LINUX_SIGIO);
	signal(SIGWINCH, SIG_IGN);
}

/* I/O interrupts are raised by the host, at CPU 0. */
void send_sigio_to_self(void)
{
	pthread_kill(linoxs_cpu_threads[0], SIGIO);
}

int change_sig(int signal, int on)
{
	sigset_t set;
	int dsig = linoxs_sig_to_darwin(signal);
	int err;

	if (!dsig)
		return -LINUX_EINVAL;
	sigemptyset(&set);
	sigaddset(&set, dsig);
	err = pthread_sigmask(on ? SIG_UNBLOCK : SIG_BLOCK, &set, NULL);
	return err ? -linoxs_errno(err) : 0;
}

void block_signals(void)
{
	if (!signals_enabled)
		return;
	barrier();
	signals_enabled = 0;
	barrier();
}

void unblock_signals(void)
{
	unsigned int save_pending;

	if (signals_enabled == 1)
		return;

	signals_enabled = 1;
	barrier();

	/* The IRQ handlers return with interrupts off, so interrupts may
	 * have arrived meanwhile: loop until nothing is pending. */
	for (;;) {
		barrier();
		save_pending = signals_pending;
		if (save_pending == 0)
			return;
		signals_pending = 0;

		/* The handlers expect interrupts off. */
		signals_enabled = 0;
		barrier();
		linoxs_up->um_trace_signals_off();

		/* SIGIO first: the alarm handler may schedule. */
		if (save_pending & SIGIO_MASK)
			sig_handler_common(LINUX_SIGIO, NULL, NULL);

		if (save_pending & SIGCHLD_MASK) {
			union pt_regs_buf rb;

			memset(&rb.r, 0, sizeof(rb.r));
			linoxs_up->sigchld_handler(LINUX_SIGCHLD, NULL, &rb.r,
						   NULL);
		}

		if (save_pending & SIGIPI_MASK)
			linoxs_run_ipis();

		if ((save_pending & SIGALRM_MASK) &&
		    !(signals_active & SIGALRM_MASK)) {
			int user = pending_alarm_user;

			pending_alarm_user = 0;
			timer_real_alarm_handler(NULL, user);
		}

		/* Inside the timer handler: rerun only for a new SIGIO or
		 * IPI. */
		if (!(signals_pending & (SIGIO_MASK | SIGIPI_MASK)) &&
		    (signals_active & SIGALRM_MASK))
			return;

		linoxs_up->um_trace_signals_on();
		signals_enabled = 1;
		barrier();
	}
}

int um_get_signals(void)
{
	return signals_enabled;
}

int um_set_signals(int enable)
{
	int ret;

	if (signals_enabled == enable)
		return enable;
	ret = signals_enabled;
	if (enable)
		unblock_signals();
	else
		block_signals();
	return ret;
}

int um_set_signals_trace(int enable)
{
	int ret;

	if (signals_enabled == enable)
		return enable;
	ret = signals_enabled;
	if (enable)
		linoxs_up->unblock_signals_trace();
	else
		linoxs_up->block_signals_trace();
	return ret;
}

/* Time-travel only (CONFIG_UML_TIME_TRAVEL_SUPPORT=n). */
void block_signals_hard(void)
{
}

void unblock_signals_hard(void)
{
}

void mark_sigio_pending(void)
{
	signals_pending |= SIGIO_MASK;
}

/* No sigio helper thread: every fd's readiness reaches the kernel through
 * the kqueue in irq.c, so nothing needs registering here. */
int add_sigio_fd(int fd)
{
	(void)fd;
	return 0;
}

int ignore_sigio_fd(int fd)
{
	(void)fd;
	return 0;
}

int __add_sigio_fd(int fd)
{
	(void)fd;
	return 0;
}

int __ignore_sigio_fd(int fd)
{
	(void)fd;
	return 0;
}

void maybe_sigio_broken(int fd)
{
	(void)fd;
}

void sigio_broken(void)
{
}

/*
 * Host signals for the guest (`linoxs run`): SIGINT, SIGTERM, SIGHUP and
 * SIGQUIT sent to this process go, as Linux signal numbers, down a pipe the
 * kernel watches (os-linoxs/hostfd.c), which sends them to init. Until the
 * kernel has asked for the pipe, and from the third SIGINT on (a guest that
 * ignores them), they end the process as before.
 */
static int host_sig_pipe[2] = { -1, -1 };
static volatile sig_atomic_t host_sig_taken, host_sigints;
static void (*host_sig_fatal)(int);

static void host_signal(int dsig)
{
	unsigned char lsig = (unsigned char)linoxs_sig_from_darwin(dsig);
	int save_errno = errno;

	if (dsig == SIGINT)
		host_sigints++;
	if (!host_sig_taken || (dsig == SIGINT && host_sigints >= 3) ||
	    write(host_sig_pipe[1], &lsig, 1) != 1) {
		host_sig_fatal(dsig);
		return;
	}
	errno = save_errno;
}

void linoxs_host_signals_init(void (*fatal)(int))
{
	static const int sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
	struct sigaction sa = { 0 };

	host_sig_fatal = fatal;
	if (pipe(host_sig_pipe) == 0) {
		fcntl(host_sig_pipe[0], F_SETFD, FD_CLOEXEC);
		fcntl(host_sig_pipe[1], F_SETFD, FD_CLOEXEC);
		fcntl(host_sig_pipe[1], F_SETFL, O_NONBLOCK);
	}
	sigemptyset(&sa.sa_mask);
	sa.sa_handler = host_signal;
	for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
		sigaction(sigs[i], &sa, NULL);
}

int os_host_signal_fd(void)
{
	if (host_sig_pipe[0] < 0)
		return -LINUX_ENOSYS;
	host_sig_taken = 1;
	return host_sig_pipe[0];
}

static int host_sig_fatal_set(void)
{
	return host_sig_fatal != NULL;
}

/* Window size changes (`linoxs run` on a terminal): register_winch in
 * the kernel's chan_user.c watches this pipe; the SIGWINCH handler writes
 * to it, then raises WINCH_IRQ as before. */
static int winch_pipe[2] = { -1, -1 };

int os_winch_fd(void)
{
	if (winch_pipe[0] < 0) {
		if (pipe(winch_pipe))
			return NEG_ERRNO();
		for (int i = 0; i < 2; i++) {
			fcntl(winch_pipe[i], F_SETFD, FD_CLOEXEC);
			fcntl(winch_pipe[i], F_SETFL, O_NONBLOCK);
		}
	}
	return winch_pipe[0];
}

static void winch_poke(void)
{
	if (winch_pipe[1] >= 0)
		(void)!write(winch_pipe[1], "w", 1);
}

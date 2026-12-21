// SPDX-License-Identifier: GPL-2.0
/*
 * Spike 2.1, option (a): the interface between a Mach-O host process and an
 * ELF "kernel" it loads. Shared by both sides, so it must mean the same thing
 * under Apple's arm64 ABI and the Linux AAPCS64:
 *
 *  - no variadic functions (Apple passes variadic arguments on the stack,
 *    Linux in registers);
 *  - no char/short parameters (Apple requires the caller to extend them,
 *    Linux does not);
 *  - at most 8 integer/pointer arguments (stack-argument packing differs);
 *  - the ELF side is built with -ffixed-x18, because macOS may clobber x18
 *    at any time.
 */
#ifndef LINOXS_HOSTCALL_H
#define LINOXS_HOSTCALL_H

struct host_sigctx {
	int sig;
	int pad;
	unsigned long pc;
	unsigned long sp;
	unsigned long fault_addr; /* SIGSEGV/SIGBUS only */
};

/* The handler may change ctx->pc; the host writes it back before returning
 * (UML's exception-table fixups need this). */
typedef void (*guest_sig_handler)(struct host_sigctx *ctx);

struct hostcalls {
	long version;
	long (*write)(int fd, const void *buf, unsigned long len);
	void *(*map_anon)(unsigned long len, int prot); /* prot: 1 R, 2 W, 4 X; 0 = none */
	long (*now_ns)(void);
	/* Deliver SIGALRM to the process every period_ns (0 disarms). */
	int (*set_timer_ns)(long period_ns);
	/* Route host SIGALRM, SIGSEGV and SIGBUS to the guest. */
	void (*set_sig_handler)(guest_sig_handler handler);
	/* Unblock SIGALRM/SIGSEGV/SIGBUS after a guest longjmp out of a handler. */
	void (*unblock_signals)(void);
	/* Run fn(arg) on a new host thread and wait for it. */
	long (*run_on_thread)(long (*fn)(void *), void *arg);
};

#define HOSTCALL_VERSION 1

typedef long (*guest_entry)(const struct hostcalls *h);

#endif

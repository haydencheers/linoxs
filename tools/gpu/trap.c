// SPDX-License-Identifier: GPL-2.0
/*
 * Two things that Chromium needs of the kernel: SIGSYS for a system call that
 * a seccomp filter forbids has to say where the call was, and a tracer can
 * read another thread's TLS register. Prints "ok", or what is wrong.
 */
#define _GNU_SOURCE
#include <elf.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

static volatile int bad;

static void trapped(int s, siginfo_t *i, void *v)
{
	mcontext_t *m = &((ucontext_t *)v)->uc_mcontext;

	bad = (unsigned long)i->si_call_addr != m->pc || i->si_syscall != SYS_getppid || m->regs[8] != SYS_getppid ||
	      i->si_errno != 7;
	m->regs[0] = 1234;
}

int main(void)
{
	struct sock_filter f[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getppid, 0, 1),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP | 7),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog g = { 4, f };
	struct sigaction a = { .sa_sigaction = trapped, .sa_flags = SA_SIGINFO };
	unsigned long tls = 0, mine;
	struct iovec v = { &tls, sizeof(tls) };
	pid_t p = fork();

	if (!p) {
		ptrace(PTRACE_TRACEME, 0, 0, 0);
		raise(SIGSTOP);
		_exit(0);
	}
	waitpid(p, NULL, 0);
	asm("mrs %0, tpidr_el0" : "=r"(mine));
	if (ptrace(PTRACE_GETREGSET, p, NT_ARM_TLS, &v) || tls != mine)
		return puts("TLS register"), 1;
	kill(p, SIGKILL);
	sigaction(SIGSYS, &a, NULL);
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &g) || syscall(SYS_getppid) != 1234 || bad)
		return puts("SIGSYS"), 1;
	puts("ok");
	return 0;
}

// SPDX-License-Identifier: GPL-2.0
/* signals: handlers run and return (sigreturn), kill between processes,
 * alarm + pause, a SIGSEGV handler sees the fault address, SIG_DFL kills. */
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "m3.h"
static volatile int got_usr1, got_alrm;
static volatile void *fault_addr;
static sigjmp_buf jb;
static void on_usr1(int s) { (void)s; got_usr1++; }
static void on_alrm(int s) { (void)s; got_alrm++; }
static void on_segv(int s, siginfo_t *si, void *uc) { (void)s; (void)uc; fault_addr = si->si_addr; siglongjmp(jb, 1); }
int main(void)
{
	signal(SIGUSR1, on_usr1);
	raise(SIGUSR1);
	CHECK(got_usr1 == 1, "raise(SIGUSR1): handler ran and returned");

	/* callee-saved and FP state survive a handler */
	volatile double d = 1.5;
	kill(getpid(), SIGUSR1);
	CHECK(got_usr1 == 2 && d == 1.5, "kill(self): handler ran again, FP state intact");

	int fds[2], st;
	pipe(fds);
	pid_t p = fork();
	if (p == 0) {
		got_usr1 = 0;
		close(fds[0]);
		write(fds[1], "r", 1);
		while (!got_usr1)
			pause();
		_exit(7);
	}
	char c;
	read(fds[0], &c, 1);
	kill(p, SIGUSR1);
	waitpid(p, &st, 0);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 7, "parent's SIGUSR1 wakes the child's pause");

	signal(SIGALRM, on_alrm);
	alarm(1);
	pause();
	CHECK(got_alrm == 1, "alarm(1) + pause");

	struct sigaction sa = { 0 };
	sa.sa_sigaction = on_segv;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &sa, NULL);
	char *m = mmap(NULL, 16384, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (!sigsetjmp(jb, 1))
		m[100] = 1;
	CHECK(fault_addr == m + 100, "SIGSEGV handler: si_addr %p, expected %p", fault_addr, (void *)(m + 100));

	p = fork();
	if (p == 0) {
		signal(SIGSEGV, SIG_DFL);
		*(volatile int *)8 = 1;
		_exit(0);
	}
	waitpid(p, &st, 0);
	CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV, "null write kills with SIGSEGV");

	p = fork();
	if (p == 0) {
		for (;;)
			pause();
	}
	kill(p, SIGKILL);
	waitpid(p, &st, 0);
	CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "SIGKILL");
	DONE();
}

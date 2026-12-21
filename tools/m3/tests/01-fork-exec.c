// SPDX-License-Identifier: GPL-2.0
/* fork, exec, wait: exit statuses and argv/env survive exec. */
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "m3.h"
int main(void)
{
	int st;
	pid_t p = fork();
	if (p == 0)
		_exit(42);
	CHECK(p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 42,
	      "fork + _exit(42) + waitpid -> status %d", WEXITSTATUS(st));

	int fds[2];
	pipe(fds);
	p = fork();
	if (p == 0) {
		dup2(fds[1], 1);
		close(fds[0]);
		char *argv[] = { "echo", "hello", "from", "exec", NULL };
		char *envp[] = { "X=1", NULL };
		execve("/bin/busybox", argv, envp);
		_exit(127);
	}
	close(fds[1]);
	char buf[64] = { 0 };
	int n = 0, r;
	while ((r = read(fds[0], buf + n, sizeof(buf) - 1 - n)) > 0)
		n += r;
	waitpid(p, &st, 0);
	CHECK(!strcmp(buf, "hello from exec\n") && WIFEXITED(st) && WEXITSTATUS(st) == 0,
	      "execve busybox echo -> \"%.*s\"", n > 0 ? n - 1 : 0, buf);

	/* 100 sequential fork+exec+wait: address spaces are created and
	 * destroyed (and their ASIDs reused) without leaking or crashing. */
	int ok = 1;
	for (int i = 0; i < 100 && ok; i++) {
		p = fork();
		if (p == 0) {
			char *argv[] = { "true", NULL };
			execve("/bin/busybox", argv, NULL);
			_exit(127);
		}
		ok = waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0;
	}
	CHECK(ok, "100 x fork+exec+wait");

	p = fork();
	if (p == 0) {
		execve("/nonexistent", (char *[]){ "x", NULL }, NULL);
		_exit(99);
	}
	waitpid(p, &st, 0);
	CHECK(WEXITSTATUS(st) == 99, "exec of a missing file fails and returns");
	DONE();
}

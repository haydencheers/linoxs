// SPDX-License-Identifier: GPL-2.0
/* BusyBox shell: pipelines, subshells, redirection, background jobs. */
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "m3.h"
static int sh(const char *cmd, char *out, int len)
{
	int fds[2], st, n = 0, r;
	pipe(fds);
	pid_t p = fork();
	if (p == 0) {
		dup2(fds[1], 1);
		close(fds[0]);
		execl("/bin/sh", "sh", "-c", cmd, (char *)0);
		_exit(127);
	}
	close(fds[1]);
	while ((r = read(fds[0], out + n, len - 1 - n)) > 0)
		n += r;
	out[n] = 0;
	close(fds[0]);
	waitpid(p, &st, 0);
	return WEXITSTATUS(st);
}
int main(void)
{
	char out[4096];
	CHECK(sh("seq 1 1000 | grep 7 | wc -l", out, sizeof(out)) == 0 && atoi(out) == 271,
	      "seq | grep | wc -l -> %s", strtok(out, "\n"));
	CHECK(sh("x=$( (echo a; echo b) | tr ab AB ); echo $x", out, sizeof(out)) == 0 && !strcmp(out, "A B\n"),
	      "subshell + command substitution -> %s", strtok(out, "\n"));
	CHECK(sh("echo hi > /tmp/f && cat < /tmp/f && rm /tmp/f", out, sizeof(out)) == 0 && !strcmp(out, "hi\n"),
	      "redirection through tmpfs");
	CHECK(sh("sleep 0.2 & a=$!; echo bg; wait $a; echo $?", out, sizeof(out)) == 0 && !strcmp(out, "bg\n0\n"),
	      "background job + wait");
	CHECK(sh("ls / | wc -l", out, sizeof(out)) == 0 && atoi(out) >= 8, "ls / lists %d entries", atoi(out));
	DONE();
}

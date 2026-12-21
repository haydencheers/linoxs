// SPDX-License-Identifier: GPL-2.0
/* pipes: 4 MiB through a pipe between processes, data intact; EOF; EPIPE. */
#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "m3.h"
#define TOTAL (4 << 20)
int main(void)
{
	int fds[2], st;
	pipe(fds);
	pid_t p = fork();
	if (p == 0) {
		close(fds[0]);
		unsigned char buf[8192];
		unsigned x = 1;
		for (int sent = 0; sent < TOTAL; sent += sizeof(buf)) {
			for (unsigned i = 0; i < sizeof(buf); i++)
				buf[i] = (x = x * 1103515245 + 12345) >> 16;
			if (write(fds[1], buf, sizeof(buf)) != sizeof(buf))
				_exit(1);
		}
		_exit(0);
	}
	close(fds[1]);
	unsigned char buf[5000];
	unsigned x = 1;
	long got = 0, bad = 0;
	int r;
	while ((r = read(fds[0], buf, sizeof(buf))) > 0) {
		for (int i = 0; i < r; i++)
			if (buf[i] != (unsigned char)((x = x * 1103515245 + 12345) >> 16))
				bad++;
		got += r;
	}
	waitpid(p, &st, 0);
	CHECK(got == TOTAL && bad == 0 && r == 0 && WEXITSTATUS(st) == 0,
	      "4 MiB through a pipe: %ld bytes, %ld wrong, EOF %d", got, bad, r);

	pipe(fds);
	close(fds[0]);
	signal(SIGPIPE, SIG_IGN);
	errno = 0;
	CHECK(write(fds[1], "x", 1) == -1 && errno == EPIPE, "write to a closed pipe -> EPIPE");
	DONE();
}

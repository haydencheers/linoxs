// SPDX-License-Identifier: GPL-2.0
/* net serve PORT | net client PREFIX HOST PORT: TCP between two programs.
 * Builds on Linux and macOS: the client runs in the guest (loopback) or on
 * the Mac (through a published port). The first byte picks the mode:
 *   D discard, S send, E echo. */
#include "lib.h"
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <sys/socket.h>

static char data[1 << 18];

static void *serve(void *a)
{
	int s = (int)(intptr_t)a;
	char mode;
	ssize_t n;

	if (read(s, &mode, 1) == 1) {
		char *b = malloc(1 << 18);
		if (mode == 'S')
			while (write(s, data, sizeof(data)) > 0)
				;
		else
			while ((n = read(s, b, 1 << 18)) > 0)
				if (mode == 'E' && write(s, b, n) != n)
					break;
		free(b);
	}
	close(s);
	return NULL;
}

static int dial(const char *host, int port, char mode)
{
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
	struct timeval tv = { .tv_sec = 20 };
	int s = socket(AF_INET, SOCK_STREAM, 0), on = 1;

	inet_pton(AF_INET, host, &a.sin_addr);
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	if (connect(s, (struct sockaddr *)&a, sizeof(a)))
		return close(s), -1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	if (write(s, &mode, 1) != 1)
		return close(s), -1;
	return s;
}

/* Is the real server there? A port proxy accepts before the guest does. */
static int echo(const char *h, int p)
{
	char c = 'x', d = 0;
	int s = dial(h, p, 'E');
	if (s < 0)
		return 0;
	int ok = write(s, &c, 1) == 1 && read(s, &d, 1) == 1 && d == 'x';
	close(s);
	return ok;
}

int main(int argc, char **argv)
{
	signal(SIGPIPE, SIG_IGN);
	if (argc == 3) {
		struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(atoi(argv[2])) };
		int l = socket(AF_INET, SOCK_STREAM, 0), on = 1;
		setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
		if (bind(l, (struct sockaddr *)&a, sizeof(a)) || listen(l, 128))
			die("listen");
		while (1) {
			int s = accept(l, NULL, NULL);
			pthread_t t;
			if (s < 0)
				die("accept");
			setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
			pthread_create(&t, NULL, serve, (void *)(intptr_t)s);
			pthread_detach(t);
		}
	}
	if (argc != 5)
		return 2;
	const char *h = argv[3];
	int port = atoi(argv[4]), s, n;
	char name[96], c = 'x';
	double t = now(), e;
	int64_t total = 0;
	ssize_t r;

	while (!echo(h, port)) {
		if (now() - t > 40) {
			fprintf(stderr, "no server at %s:%d\n", h, port);
			return 1;
		}
		usleep(50000);
	}
#define NAME(x) (snprintf(name, sizeof(name), "%s_%s", argv[2], x), name)
	if ((s = dial(h, port, 'S')) < 0)
		die("connect");
	for (t = now(); (e = now() - t) < 1.5; total += r)
		if ((r = read(s, data, sizeof(data))) <= 0)
			die("receive");
	close(s);
	metric(NAME("from_server"), total * 8 / e / 1e9, "Gbit/s", "up");
	if ((s = dial(h, port, 'D')) < 0)
		die("connect");
	for (total = 0, t = now(); (e = now() - t) < 1.5; total += r)
		if ((r = write(s, data, sizeof(data))) <= 0)
			die("send");
	close(s);
	metric(NAME("to_server"), total * 8 / e / 1e9, "Gbit/s", "up");
	if ((s = dial(h, port, 'E')) < 0)
		die("connect");
	for (n = 0, t = now(); (e = now() - t) < 1; n++)
		if (write(s, &c, 1) != 1 || read(s, &c, 1) != 1)
			die("round trip");
	close(s);
	metric(NAME("round_trip"), e / n * 1e6, "us", "down");
	/* 800: closed connections hold a client port for a while, and the
	 * Mac has only 16384 */
	for (n = 0, t = now(); n < 800 && now() - t < 4; n++)
		if (!echo(h, port))
			die("connect");
	e = now() - t;
	metric(NAME("new_connection"), e / n * 1e6, "us", "down");
	return 0;
}

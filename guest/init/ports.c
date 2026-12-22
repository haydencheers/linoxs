// SPDX-License-Identifier: GPL-2.0
/*
 * Ports forwarded by themselves (plan R.2): a program in an environment that
 * listens on a TCP port is reachable on the Mac's localhost under the same
 * number, without -p, as in VS Code or OrbStack.
 *
 * A process of its own looks at /proc/net/tcp and tcp6 every second and
 * tells process 1 through a pipe: "+PORT" when one is listened on, "-PORT"
 * when it is not any more. Process 1 passes that on to the keeper (S_PORT),
 * which has the network helper forward 127.0.0.1:PORT on the Mac to
 * 10.0.2.15:PORT here.
 *
 * Many development servers listen on localhost only (127.0.0.1 or ::1), which
 * the helper's connections to 10.0.2.15 do not reach. For those this process
 * listens on 10.0.2.15 itself and relays each connection to the loopback
 * address that the program has.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "init.h"

#define MAX_PORTS	256
#define MAX_RELAYS	64
#define MAX_CONNS	256
#define BUF		65536

enum { NONE, DIRECT, LOOP4, LOOP6 };

static struct relay {
	int port, fd, v6;		/* listening on 10.0.2.15:PORT */
	unsigned long inode;
} relays[MAX_RELAYS];

static struct conn {
	int fd[2];			/* the Mac's side, the program's */
	char *buf[2];			/* what is read from fd[i], for the other */
	size_t len[2];
	int shut[2];			/* fd[i] has ended */
	int connecting;
} conns[MAX_CONNS];

static int told[65536 / 8];		/* bit set: the keeper has heard of it */
static int out_fd;

static int is_relay_inode(unsigned long ino)
{
	for (int i = 0; i < MAX_RELAYS; i++)
		if (relays[i].fd > 0 && relays[i].inode == ino)
			return 1;
	return 0;
}

/* What each port is listened on as: the strongest kind seen */
static void scan(const char *file, int v6, unsigned char *kind)
{
	FILE *f = fopen(file, "re");
	char line[512];

	if (!f)
		return;
	if (!fgets(line, sizeof(line), f)) {	/* the heading */
		fclose(f);
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		char local[64], remote[64];
		unsigned st, port;
		unsigned long inode = 0;
		if (sscanf(line, " %*d: %63s %63s %x %*s %*s %*s %*d %*d %lu", local, remote, &st, &inode) < 4 || st != 0x0A)
			continue;
		char *colon = strchr(local, ':');
		if (!colon || sscanf(colon + 1, "%x", &port) != 1 || !port || port > 65535 || is_relay_inode(inode))
			continue;
		*colon = 0;
		int k = NONE;
		if (!v6) {
			if (!strcmp(local, "00000000") || !strcmp(local, "0F02000A"))
				k = DIRECT;
			else if (!strcmp(local, "0100007F"))
				k = LOOP4;
		} else {
			if (!strcmp(local, "00000000000000000000000000000000"))
				k = DIRECT;
			else if (!strcmp(local, "00000000000000000000000001000000"))
				k = LOOP6;
			else if (!strcmp(local, "0000000000000000FFFF00000F02000A"))
				k = DIRECT;
		}
		/* DIRECT before LOOP4 before LOOP6 */
		if (k != NONE && (kind[port] == NONE || k < kind[port]))
			kind[port] = (unsigned char)k;
	}
	fclose(f);
}

static void tell(char sign, int port)
{
	char b[16];
	int n = snprintf(b, sizeof(b), "%c%d\n", sign, port);

	if (write(out_fd, b, (size_t)n) < 0 && errno == EPIPE)
		_exit(0);
}

static void relay_stop(struct relay *r)
{
	close(r->fd);
	memset(r, 0, sizeof(*r));
}

static void relay_start(int port, int v6)
{
	struct relay *r = NULL;

	for (int i = 0; i < MAX_RELAYS && !r; i++)
		if (relays[i].fd <= 0)
			r = &relays[i];
	if (!r)
		return;
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
	inet_pton(AF_INET, "10.0.2.15", &a.sin_addr);
	int s = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;
	struct stat st;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 64) || fstat(s, &st)) {
		if (s >= 0)
			close(s);
		return;
	}
	*r = (struct relay){ port, s, v6, (unsigned long)st.st_ino };
}

static struct relay *relay_of(int port)
{
	for (int i = 0; i < MAX_RELAYS; i++)
		if (relays[i].fd > 0 && relays[i].port == port)
			return &relays[i];
	return NULL;
}

static void conn_end(struct conn *c)
{
	for (int i = 0; i < 2; i++) {
		if (c->fd[i] >= 0)
			close(c->fd[i]);
		free(c->buf[i]);
	}
	memset(c, 0, sizeof(*c));
}

static void accept_one(struct relay *r)
{
	int in = accept4(r->fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	struct conn *c = NULL;

	if (in < 0)
		return;
	for (int i = 0; i < MAX_CONNS && !c; i++)
		if (!conns[i].buf[0])
			c = &conns[i];
	int out = socket(r->v6 ? AF_INET6 : AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (!c || out < 0) {
		close(in);
		if (out >= 0)
			close(out);
		return;
	}
	int rc;
	if (r->v6) {
		struct sockaddr_in6 a = { .sin6_family = AF_INET6, .sin6_port = htons((uint16_t)r->port), .sin6_addr = IN6ADDR_LOOPBACK_INIT };
		rc = connect(out, (struct sockaddr *)&a, sizeof(a));
	} else {
		struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)r->port),
					 .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
		rc = connect(out, (struct sockaddr *)&a, sizeof(a));
	}
	if (rc && errno != EINPROGRESS) {
		close(in);
		close(out);
		return;
	}
	int one = 1;
	setsockopt(in, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	setsockopt(out, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	*c = (struct conn){ { in, out }, { malloc(BUF), malloc(BUF) }, { 0, 0 }, { 0, 0 }, rc != 0 };
	if (!c->buf[0] || !c->buf[1])
		conn_end(c);
}

/* Moves what there is; 0: the connection is over */
static int pump(struct conn *c, short *ev)
{
	if (c->connecting) {
		int err = 0;
		socklen_t n = sizeof(err);
		if (!(ev[1] & (POLLOUT | POLLERR | POLLHUP)))
			return 1;
		if (getsockopt(c->fd[1], SOL_SOCKET, SO_ERROR, &err, &n) || err)
			return 0;
		c->connecting = 0;
	}
	for (int i = 0; i < 2; i++) {
		int o = !i;
		if (!c->shut[i] && c->len[i] < BUF && ev[i] & (POLLIN | POLLHUP | POLLERR)) {
			ssize_t r = read(c->fd[i], c->buf[i] + c->len[i], BUF - c->len[i]);
			if (r > 0)
				c->len[i] += (size_t)r;
			else if (r == 0 || (errno != EAGAIN && errno != EINTR))
				c->shut[i] = 1;
		}
		if (c->len[i]) {
			ssize_t w = write(c->fd[o], c->buf[i], c->len[i]);
			if (w > 0) {
				memmove(c->buf[i], c->buf[i] + w, c->len[i] - (size_t)w);
				c->len[i] -= (size_t)w;
			} else if (w < 0 && errno != EAGAIN && errno != EINTR) {
				return 0;
			}
		}
		if (c->shut[i] && !c->len[i] && c->shut[i] == 1) {
			shutdown(c->fd[o], SHUT_WR);
			c->shut[i] = 2;
		}
	}
	return !(c->shut[0] == 2 && c->shut[1] == 2);
}

static void watch(void)
{
	static unsigned char kind[65536];
	static struct pollfd pf[1 + MAX_RELAYS + 2 * MAX_CONNS];
	long long next = 0, changed = 0;

	signal(SIGPIPE, SIG_IGN);
	prctl(PR_SET_NAME, "linoxs-ports");
	for (;;) {
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		long long now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
		if (now >= next) {
			/* Each look wakes the machine: every second for a while
			 * after a change, else every three (an idle environment
			 * took 0.6% of a CPU at once a second, 0.1% without) */
			if (!changed)
				changed = now;
			next = now + (now - changed < 30000 ? 1000 : 3000);
			memset(kind, 0, sizeof(kind));
			scan("/proc/net/tcp", 0, kind);
			scan("/proc/net/tcp6", 1, kind);
			for (int p = 1; p < 65536; p++) {
				if (!kind[p] && !(told[p / 8] & (1 << (p % 8))))
					continue;	/* nothing there, nor before */
				struct relay *r = relay_of(p);
				int want = kind[p] == LOOP4 || kind[p] == LOOP6;
				if (r && (!want || r->v6 != (kind[p] == LOOP6)))
					relay_stop(r), r = NULL;
				if (want && !r)
					relay_start(p, kind[p] == LOOP6);
				int on = kind[p] == DIRECT || (want && relay_of(p));
				int was = !!(told[p / 8] & (1 << (p % 8)));
				if (on != was) {
					tell(on ? '+' : '-', p);
					told[p / 8] ^= 1 << (p % 8);
					changed = now;
				}
			}
		}
		int n = 0;
		for (int i = 0; i < MAX_RELAYS; i++)
			if (relays[i].fd > 0)
				pf[n++] = (struct pollfd){ relays[i].fd, POLLIN, 0 };
		int first_conn = n;
		for (int i = 0; i < MAX_CONNS; i++) {
			struct conn *c = &conns[i];
			if (!c->buf[0])
				continue;
			for (int k = 0; k < 2; k++) {
				short e = 0;
				if (!c->shut[k] && c->len[k] < BUF && !(k == 1 && c->connecting))
					e |= POLLIN;
				if (c->len[!k] || (k == 1 && c->connecting))
					e |= POLLOUT;
				pf[n++] = (struct pollfd){ c->fd[k], e, 0 };
			}
		}
		int r = poll(pf, (nfds_t)n, (int)(next - now > 0 ? next - now : 0));
		if (r <= 0)
			continue;
		int at = 0;
		for (int i = 0; i < MAX_RELAYS; i++)
			if (relays[i].fd > 0 && at < first_conn) {
				if (pf[at++].revents & POLLIN)
					for (int k = 0; k < 16; k++)
						accept_one(&relays[i]);
			}
		at = first_conn;
		for (int i = 0; i < MAX_CONNS && at < n; i++) {
			struct conn *c = &conns[i];
			if (!c->buf[0] || pf[at].fd != c->fd[0])
				continue;
			short ev[2] = { pf[at].revents, pf[at + 1].revents };
			at += 2;
			if (!pump(c, ev))
				conn_end(c);
		}
	}
}

/* Starts the watcher; its pipe, to read "+PORT" and "-PORT" lines from */
pid_t ports_pid;	/* the watcher, which shut_down ends (sessions.c) */

int ports_start(void)
{
	int p[2];

	if (pipe2(p, O_CLOEXEC))
		return -1;
	pid_t pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	if (!pid) {
		/* None of init's: it never execs, and one of them is the socket
		 * where systemd says it is ready, which a reboot binds again */
		int null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 1);
		for (int fd = 3; fd < 1024; fd++)
			if (fd != p[1])
				close(fd);
		out_fd = p[1];
		for (int i = 0; i < MAX_CONNS; i++)
			conns[i].fd[0] = conns[i].fd[1] = -1;
		watch();
		_exit(0);
	}
	close(p[1]);
	ports_pid = pid;
	fcntl(p[0], F_SETFL, O_NONBLOCK);
	return p[0];
}

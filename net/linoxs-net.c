// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-net: the userspace NAT behind a linoxs guest's eth0.
 *
 *   linoxs-net --fd N --parent PID [--mtu BYTES] [-p [ADDR:]HOST:GUEST[/tcp|/udp]]...
 *
 * fd N is one end of a unix datagram socketpair; each datagram is one
 * Ethernet frame, the other end is the kernel's eth0 (os-linoxs/net.c).
 * libslirp terminates the guest's TCP/UDP and makes ordinary host sockets,
 * so the guest reaches whatever the Mac reaches, as the user, with no
 * privileges and no network extension. Addresses are slirp's defaults:
 * guest 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3 (forwarded to the
 * Mac's resolver). -p takes Docker's form: [ADDR:]HOST:GUEST[/tcp|/udp]
 * listens on ADDR:HOST (default 127.0.0.1; 0.0.0.0 for every interface,
 * which exposes the port to the network) and forwards to GUEST in the
 * guest. IPv4 only; no port ranges.
 *
 * It exits when the frame socket closes or PID (the linoxs-vm process)
 * exits. A separate program (decision 0006): it links libslirp
 * (BSD-3-Clause) and glib (LGPL-2.1+), not the kernel.
 */
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <libslirp.h>

#define MAX_TIMERS 8
#define FRAME_MAX 65536

static int frame_fd = -1;
static int debug;

/* ---- the frame socket ---- */

static slirp_ssize_t send_packet(const void *buf, size_t len, void *opaque)
{
	(void)opaque;
	/*
	 * A full socket means that the guest is busy: wait for it. Never drop
	 * a frame: it costs TCP a timeout, and under overload connections
	 * were seen to lose the start of their data (docs/upstream-bugs.md,
	 * 11). The guest never waits for us while it receives, so this ends;
	 * if the VM goes away, the error is another one. (macOS reports a
	 * full peer as ENOBUFS, and neither a blocking send nor poll waits
	 * for it.)
	 */
	while (send(frame_fd, buf, len, MSG_DONTWAIT) < 0) {
		if (errno != EAGAIN && errno != ENOBUFS && errno != EINTR)
			return -errno;
		usleep(50);
	}
	return (slirp_ssize_t)len;
}

#include "networks.c"

static void guest_error(const char *msg, void *opaque)
{
	(void)opaque;
	if (debug)
		fprintf(stderr, "linoxs-net: guest error: %s\n", msg);
}

/* ---- clock and timers ---- */

static int64_t clock_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static int64_t clock_get_ns(void *opaque)
{
	(void)opaque;
	return clock_ns();
}

struct timer {
	int used;
	SlirpTimerId id;
	void *cb_opaque;
	int64_t expire_ms;	/* -1: not armed */
};
static struct timer timers[MAX_TIMERS];

static void *timer_new_opaque(SlirpTimerId id, void *cb_opaque, void *opaque)
{
	(void)opaque;
	for (int i = 0; i < MAX_TIMERS; i++) {
		if (!timers[i].used) {
			timers[i] = (struct timer){ 1, id, cb_opaque, -1 };
			return &timers[i];
		}
	}
	fprintf(stderr, "linoxs-net: out of timers\n");
	abort();
}

static void timer_free(void *t, void *opaque)
{
	(void)opaque;
	((struct timer *)t)->used = 0;
}

static void timer_mod(void *t, int64_t expire_ms, void *opaque)
{
	(void)opaque;
	((struct timer *)t)->expire_ms = expire_ms;
}

/* ---- poll set ---- */

static struct pollfd *pfds;
static int npfds, cap_pfds;

static int add_poll(slirp_os_socket fd, int events, void *opaque)
{
	(void)opaque;
	if (npfds == cap_pfds) {
		cap_pfds = cap_pfds ? 2 * cap_pfds : 64;
		pfds = realloc(pfds, cap_pfds * sizeof(*pfds));
		if (!pfds)
			abort();
	}
	short ev = 0;
	if (events & SLIRP_POLL_IN)
		ev |= POLLIN;
	if (events & SLIRP_POLL_OUT)
		ev |= POLLOUT;
	if (events & SLIRP_POLL_PRI)
		ev |= POLLPRI;
	pfds[npfds] = (struct pollfd){ .fd = fd, .events = ev };
	return npfds++;
}

static int get_revents(int idx, void *opaque)
{
	(void)opaque;
	short r = pfds[idx].revents;
	int ev = 0;
	if (r & POLLIN)
		ev |= SLIRP_POLL_IN;
	if (r & POLLOUT)
		ev |= SLIRP_POLL_OUT;
	if (r & POLLPRI)
		ev |= SLIRP_POLL_PRI;
	if (r & (POLLERR | POLLNVAL))
		ev |= SLIRP_POLL_ERR;
	if (r & POLLHUP)
		ev |= SLIRP_POLL_HUP;
	return ev;
}

static void register_poll_socket(slirp_os_socket s, void *opaque)
{
	(void)s;
	(void)opaque;
}

static void unregister_poll_socket(slirp_os_socket s, void *opaque)
{
	(void)s;
	(void)opaque;
}

static void notify(void *opaque)
{
	(void)opaque;	/* single-threaded: the next loop iteration sees it */
}

static const SlirpCb callbacks = {
	.send_packet = send_packet,
	.guest_error = guest_error,
	.clock_get_ns = clock_get_ns,
	.timer_free = timer_free,
	.timer_mod = timer_mod,
	.notify = notify,
	.timer_new_opaque = timer_new_opaque,
	.register_poll_socket = register_poll_socket,
	.unregister_poll_socket = unregister_poll_socket,
};

/* ---- ports forwarded by themselves (linoxs's keeper, plan R.2) ---- */

/* "+PORT": forward the Mac's 127.0.0.1:PORT to the guest's; "-PORT": no
 * more. Answers "ok PORT", "no PORT" (taken on the Mac), "off PORT". */
static int control(Slirp *slirp, int fd, struct in_addr lo, struct in_addr guest)
{
	static char b[4096];
	static size_t n;
	ssize_t r = read(fd, b + n, sizeof(b) - 1 - n);

	if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR))
		return -1;
	if (r < 0)
		return 0;
	n += (size_t)r;
	b[n] = 0;
	char *line = b, *end;
	while ((end = strchr(line, '\n'))) {
		*end = 0;
		int port = atoi(line + 1);
		char a[32];
		int k = 0;
		if (port > 0 && port < 65536 && *line == '+')
			k = snprintf(a, sizeof(a), "%s %d\n", slirp_add_hostfwd(slirp, 0, lo, port, guest, port) < 0 ? "no" : "ok", port);
		else if (port > 0 && port < 65536 && *line == '-') {
			slirp_remove_hostfwd(slirp, 0, lo, port);
			k = snprintf(a, sizeof(a), "off %d\n", port);
		}
		if (k)
			(void)!write(fd, a, (size_t)k);
		line = end + 1;
	}
	n -= (size_t)(line - b);
	memmove(b, line, n);
	return 0;
}

/* ---- main ---- */

static void usage(void)
{
	fprintf(stderr, "usage: linoxs-net --fd N --parent PID [--mtu BYTES] [-p [ADDR:]HOST:GUEST[/tcp|/udp]]... [--debug]\n");
	exit(2);
}

static int parse_port(const char *s, char **end)
{
	long v = strtol(s, end, 10);
	if (*end == s || v < 1 || v > 65535)
		return -1;
	return (int)v;
}

int main(int argc, char **argv)
{
	pid_t parent = 0;
	int ready = -1, mtu = 1500, ctl = -1;
	const char *fwd[64];
	int nfwd = 0;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (!strcmp(a, "--fd") && i + 1 < argc)
			frame_fd = atoi(argv[++i]);
		else if (!strcmp(a, "--parent") && i + 1 < argc)
			parent = (pid_t)atoi(argv[++i]);
		else if (!strcmp(a, "-p") && i + 1 < argc && nfwd < 64)
			fwd[nfwd++] = argv[++i];
		else if (!strcmp(a, "--ready") && i + 1 < argc)
			ready = atoi(argv[++i]);
		else if (!strcmp(a, "--network") && i + 1 < argc) {
			if (net_add(argv[++i]) < 0) {
				fprintf(stderr, "linoxs-net: --network %s: cannot join it\n", argv[i]);
				return 1;
			}
		} else if (!strcmp(a, "--control") && i + 1 < argc)
			ctl = atoi(argv[++i]);
		else if (!strcmp(a, "--mtu") && i + 1 < argc)
			mtu = atoi(argv[++i]);
		else if (!strcmp(a, "--debug"))
			debug = 1;
		else
			usage();
	}
	if (frame_fd < 0 || parent <= 0 || mtu < 576 || mtu > 65520)
		usage();
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);	/* ^C is the guest program's */

	/* Exit with the VM: kqueue tells us when the parent exits. */
	int kq = kqueue();
	struct kevent kev;
	EV_SET(&kev, parent, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, NULL);
	if (kq < 0 || kevent(kq, &kev, 1, NULL, 0, NULL) < 0) {
		if (errno == ESRCH)
			return 0;	/* already gone */
		fprintf(stderr, "linoxs-net: watching pid %d: %s\n", (int)parent,
			strerror(errno));
		return 1;
	}

	SlirpConfig cfg = {
		.version = 6,
		.in_enabled = true,
		.disable_host_loopback = false,
		.if_mtu = (size_t)mtu,
		.if_mru = (size_t)mtu,
		.vhostname = "linoxs",
	};
	inet_pton(AF_INET, "10.0.2.0", &cfg.vnetwork);
	inet_pton(AF_INET, "255.255.255.0", &cfg.vnetmask);
	inet_pton(AF_INET, "10.0.2.2", &cfg.vhost);
	inet_pton(AF_INET, "10.0.2.3", &cfg.vnameserver);
	inet_pton(AF_INET, "10.0.2.15", &cfg.vdhcp_start);

	Slirp *slirp = slirp_new(&cfg, &callbacks, NULL);
	if (!slirp) {
		fprintf(stderr, "linoxs-net: slirp_new failed\n");
		return 1;
	}

	struct in_addr lo, guest;
	inet_pton(AF_INET, "127.0.0.1", &lo);
	inet_pton(AF_INET, "10.0.2.15", &guest);
	for (int i = 0; i < nfwd; i++) {
		char spec[128], *s = spec, *e, *proto, *last;
		struct in_addr addr = lo;
		int udp = 0, hp, gp;

		snprintf(spec, sizeof(spec), "%s", fwd[i]);
		if ((proto = strchr(s, '/'))) {		/* /tcp or /udp */
			*proto++ = 0;
			if (!strcmp(proto, "udp"))
				udp = 1;
			else if (strcmp(proto, "tcp"))
				goto bad;
		}
		/* ADDR: is present when there are two colons */
		if ((last = strrchr(s, ':')) && last != strchr(s, ':')) {
			*strchr(s, ':') = 0;
			if (inet_pton(AF_INET, s, &addr) != 1)
				goto bad;
			s += strlen(s) + 1;
		}
		hp = parse_port(s, &e);
		if (hp < 0 || *e != ':' || (gp = parse_port(e + 1, &e)) < 0 || *e)
			goto bad;
		if (slirp_add_hostfwd(slirp, udp, addr, hp, guest, gp) < 0) {
			char a[INET_ADDRSTRLEN];
			fprintf(stderr, "linoxs-net: cannot listen on %s:%d/%s: %s\n",
				inet_ntop(AF_INET, &addr, a, sizeof(a)), hp,
				udp ? "udp" : "tcp", strerror(errno));
			return 1;
		}
		continue;
bad:
		fprintf(stderr, "linoxs-net: bad -p %s (want [ADDR:]HOST:GUEST[/tcp|/udp],"
			" IPv4, no ranges)\n", fwd[i]);
		return 1;
	}

	/* Every forward is listening: let linoxs start the VM. On any error
	 * above we exit instead, and linoxs sees the pipe close empty. */
	if (ready >= 0) {
		(void)!write(ready, "1", 1);
		close(ready);
	}

	static uint8_t frame[FRAME_MAX];
	for (;;) {
		uint32_t timeout = 1000;	/* ms; slirp lowers it */
		int64_t now_ms = clock_ns() / 1000000;

		for (int i = 0; i < MAX_TIMERS; i++) {
			if (timers[i].used && timers[i].expire_ms >= 0) {
				int64_t d = timers[i].expire_ms - now_ms;
				if (d < 0)
					d = 0;
				if (d < timeout)
					timeout = (uint32_t)d;
			}
		}

		npfds = 0;
		int fi = add_poll(frame_fd, SLIRP_POLL_IN, NULL);
		int ki = add_poll(kq, SLIRP_POLL_IN, NULL);
		int ci = ctl >= 0 ? add_poll(ctl, SLIRP_POLL_IN, NULL) : -1;
		int ni = npfds;
		for (int k = 0; k < nnets; k++)
			add_poll(nets[k].fd, SLIRP_POLL_IN, NULL);
		slirp_pollfds_fill_socket(slirp, &timeout, add_poll, NULL);

		int n = poll(pfds, npfds, (int)timeout);
		if (n < 0 && errno != EINTR) {
			fprintf(stderr, "linoxs-net: poll: %s\n", strerror(errno));
			return 1;
		}
		if (n > 0 && pfds[ki].revents)
			break;	/* the VM exited */
		if (n > 0 && (pfds[fi].revents & (POLLHUP | POLLERR | POLLNVAL)))
			break;
		if (n > 0 && (pfds[fi].revents & POLLIN)) {
			for (int k = 0; k < 256; k++) {
				ssize_t len = recv(frame_fd, frame, sizeof(frame), MSG_DONTWAIT);
				if (len > 0) {
					if (!net_frame(frame, (size_t)len))
						slirp_input(slirp, frame, (int)len);
					continue;
				}
				if (len == 0 || (errno != EAGAIN && errno != EINTR))
					goto out;	/* peer closed */
				break;
			}
		}
		for (int k = 0; n > 0 && k < nnets; k++)
			if (pfds[ni + k].revents)
				from_peers(&nets[k]);
		if (n > 0 && ci >= 0 && pfds[ci].revents && control(slirp, ctl, lo, guest) < 0) {
			close(ctl);
			ctl = -1;
		}
		slirp_pollfds_poll(slirp, n < 0, get_revents, NULL);

		now_ms = clock_ns() / 1000000;
		for (int i = 0; i < MAX_TIMERS; i++) {
			if (timers[i].used && timers[i].expire_ms >= 0 &&
			    timers[i].expire_ms <= now_ms) {
				timers[i].expire_ms = -1;
				slirp_handle_timer(slirp, timers[i].id, timers[i].cb_opaque);
			}
		}
	}
out:
	net_cleanup();
	slirp_cleanup(slirp);
	return 0;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * Programs as logins (plan S.4), where systemd runs: logind is asked for a
 * session, as pam_systemd does it, over D-Bus and without PAM. It makes
 * /run/user/UID and starts the user's own systemd and D-Bus, which then are the
 * same for all that linoxs starts as that user. The program is the session's
 * leader. If logind is not there, all goes on without.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "init.h"

int login_hold = -1, logged_in;

/* ---- D-Bus messages; windows.c makes some too ---- */

void m_pad(struct msg *m, size_t to)
{
	while (m->n % to)
		m->b[m->n++] = 0;
}

void m_u32(struct msg *m, uint32_t v)
{
	m_pad(m, 4);
	memcpy(m->b + m->n, &v, 4);
	m->n += 4;
}

void m_str(struct msg *m, const char *s)
{
	size_t n = strlen(s);

	m_u32(m, (uint32_t)n);
	memcpy(m->b + m->n, s, n + 1);
	m->n += n + 1;
}

void m_field(struct msg *m, char code, char type, const char *s)
{
	m_pad(m, 8);
	m->b[m->n++] = (unsigned char)code;
	m->b[m->n++] = 1;
	m->b[m->n++] = (unsigned char)type;
	m->b[m->n++] = 0;
	if (type == 'g') {
		size_t n = strlen(s);
		m->b[m->n++] = (unsigned char)n;
		memcpy(m->b + m->n, s, n + 1);
		m->n += n + 1;
	} else {
		m_str(m, s);
	}
}

static int call(int s, uint32_t serial, const char *to, const char *path, const char *iface, const char *member,
		const char *sig, const struct msg *body)
{
	struct msg m = { .b = { 'l', 1, 0, 1 }, .n = 4 };

	m_u32(&m, body ? (uint32_t)body->n : 0);
	m_u32(&m, serial);
	m_u32(&m, 0);
	m_field(&m, 1, 'o', path);
	m_field(&m, 2, 's', iface);
	m_field(&m, 3, 's', member);
	m_field(&m, 6, 's', to);
	if (sig)
		m_field(&m, 8, 'g', sig);
	uint32_t fields = (uint32_t)m.n - 16;
	memcpy(m.b + 12, &fields, 4);
	m_pad(&m, 8);
	return send(s, m.b, m.n, MSG_NOSIGNAL) != (ssize_t)m.n ||
	       (body && send(s, body->b, body->n, MSG_NOSIGNAL) != (ssize_t)body->n) ? -1 : 0;
}

/* N bytes, and a descriptor if one comes with them */
static int take(int s, unsigned char *p, size_t n, int *fd)
{
	while (n) {
		union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int) * 4)]; } c;
		struct iovec v = { p, n };
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
		ssize_t k = recvmsg(s, &m, MSG_CMSG_CLOEXEC);

		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		struct cmsghdr *h = CMSG_FIRSTHDR(&m);
		if (h && h->cmsg_type == SCM_RIGHTS)
			memcpy(fd, CMSG_DATA(h), sizeof(*fd));
		p += k;
		n -= (size_t)k;
	}
	return 0;
}

/* The answer to SERIAL, the second and last one that is asked: its body */
static ssize_t answer(int s, uint32_t serial, unsigned char *body, size_t size, int *fd)
{
	static unsigned char f[1 << 16];

	while (1) {
		unsigned char h[16];
		uint32_t len, fields;

		if (take(s, h, 16, fd))
			return -1;
		memcpy(&len, h + 4, 4);
		memcpy(&fields, h + 12, 4);
		fields = (fields + 7) / 8 * 8;
		if (h[0] != 'l' || len > size || fields > sizeof(f) || take(s, f, fields, fd) || take(s, body, len, fd))
			return -1;
		if (h[1] != 2 && h[1] != 3)
			continue;
		/* Answers come in order: the first one is Hello's. */
		if (--serial)
			continue;
		return h[1] == 2 ? (ssize_t)len : -1;
	}
}

static const char *next_str(const unsigned char *b, size_t len, size_t *at)
{
	uint32_t n;
	const char *s;

	*at = (*at + 3) & ~(size_t)3;
	if (*at + 4 > len)
		return NULL;
	memcpy(&n, b + *at, 4);
	if (n >= len || *at + 4 + n >= len || b[*at + 4 + n])
		return NULL;
	s = (const char *)b + *at + 4;
	*at += 5 + (size_t)n;
	return s;
}

static char **add(char **env, const char *name, const char *value)
{
	size_t n = strlen(name);
	int k = 0;
	char *kv;

	if (asprintf(&kv, "%s=%s", name, value) < 0)
		return env;
	for (; env[k]; k++)
		if (!strncmp(env[k], name, n) && env[k][n] == '=') {
			env[k] = kv;
			return env;
		}
	char **e = calloc((size_t)k + 2, sizeof(*e));
	if (!e)
		return env;
	memcpy(e, env, (size_t)k * sizeof(*e));
	e[k] = kv;
	return e;
}

/* We are root still, and inside of systemd's namespaces; the program will be
 * UID's. KIND: logind's type of session. Returns its environment. */
char **login(char **env, uid_t uid, const char *kind)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "/run/dbus/system_bus_socket" };
	struct timeval most = { 30, 0 };
	struct msg m = { .n = 0 };
	unsigned char body[4096];
	char line[128], bus[64], tty[64] = "";
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0), fifo = -1;
	size_t n = 0, at = 0;

	if (s < 0)
		return env;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &most, sizeof(most));
	static const char hi[] = "\0AUTH EXTERNAL 30\r\nNEGOTIATE_UNIX_FD\r\nBEGIN\r\n";	/* 30: "0", root */
	if (connect(s, (struct sockaddr *)&a, sizeof(a)) || send(s, hi, sizeof(hi) - 1, MSG_NOSIGNAL) < 0)
		goto no;
	for (int lines = 0; lines < 2; ) {		/* "OK ...", "AGREE_UNIX_FD" */
		if (n == sizeof(line) || recv(s, line + n, 1, 0) != 1)
			goto no;
		if (line[n++] != '\n')
			continue;
		if (strncmp(line, lines ? "AGREE" : "OK ", lines ? 5 : 3))
			goto no;
		lines++;
		n = 0;
	}
	if (isatty(0) && !ttyname_r(0, tty, sizeof(tty)) && !strncmp(tty, "/dev/", 5))
		memmove(tty, tty + 5, strlen(tty + 5) + 1);
	m_u32(&m, uid);
	m_u32(&m, 0);			/* the leader: who asks */
	m_str(&m, "linoxs");
	m_str(&m, kind ? kind : *tty ? "tty" : "unspecified");
	m_str(&m, "user");		/* systemd 258 starts nothing for others */
	m_str(&m, "");			/* desktop */
	m_str(&m, "");			/* seat */
	m_u32(&m, 0);
	m_str(&m, tty);
	m_str(&m, "");			/* X display */
	m_u32(&m, 0);			/* remote, its user and host */
	m_str(&m, "");
	m_str(&m, "");
	m_u32(&m, 0);			/* properties: none; those would be 8 apart */
	m_pad(&m, 8);
	if (call(s, 1, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", NULL, NULL) ||
	    call(s, 2, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
		 "CreateSession", "uusssssussbssa(sv)", &m))
		goto no;
	ssize_t len = answer(s, 2, body, sizeof(body), &fifo);
	const char *id, *run;
	if (len < 0 || !(id = next_str(body, (size_t)len, &at)) || !next_str(body, (size_t)len, &at) ||
	    !(run = next_str(body, (size_t)len, &at)))
		goto no;

	/* The session lasts as long as this descriptor is open. Process 1 gets
	 * it, as a program may close all that it does not know. */
	if (fifo >= 0 && login_hold >= 0) {
		union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c = { 0 };
		struct iovec v = { "", 1 };
		struct msghdr h = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
		c.h.cmsg_len = CMSG_LEN(sizeof(int));
		c.h.cmsg_level = SOL_SOCKET;
		c.h.cmsg_type = SCM_RIGHTS;
		memcpy(CMSG_DATA(&c.h), &fifo, sizeof(int));
		sendmsg(login_hold, &h, MSG_NOSIGNAL);
	}
	env = add(env, "XDG_SESSION_ID", id);
	env = add(env, "XDG_SESSION_CLASS", "user");
	env = add(env, "XDG_SESSION_TYPE", kind ? kind : *tty ? "tty" : "unspecified");
	if (*run) {
		logged_in = 1;
		env = add(env, "XDG_RUNTIME_DIR", run);
		snprintf(bus, sizeof(bus), "%s/bus", run);
		struct stat st;
		if (!stat(bus, &st) && S_ISSOCK(st.st_mode)) {
			char at_[80];
			snprintf(at_, sizeof(at_), "unix:path=%s", bus);
			env = add(env, "DBUS_SESSION_BUS_ADDRESS", at_);
		}
	}
no:
	if (fifo >= 0)
		close(fifo);
	close(s);
	return env;
}

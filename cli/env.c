// SPDX-License-Identifier: GPL-2.0
/*
 * Environments: named Linux systems that keep their changes (decision 0008).
 *
 * $LINOXS_HOME/envs/NAME/ (default ~/.linoxs) holds:
 *   disk.ext4    its root filesystem: an APFS clone of the image's, so it
 *                takes space only for what differs
 *   image        the image's name
 *   env workdir user entrypoint cmd    copied from the image
 *   options      create's options, one word per line
 *   lock         held (flock) by everything that belongs to a running VM
 *   sock         the keeper's socket, while it runs
 *   log          the keeper's, kernel's and init's messages from this start
 *
 * Every program is a client of the environment's keeper: a process that
 * starts linoxs-vm, passes frames between clients and the guest's init
 * (guest/init/session.h), and stops the VM after the last program. The first
 * `run` starts the keeper; later ones find it through the socket. Two
 * kernels must never mount one disk, so the keeper starts only with the
 * lock, and linoxs-vm and linoxs-net inherit it: it is free again when the
 * last of them has gone, whatever was killed.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <libproc.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/clonefile.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "cli.h"
#include "../guest/init/session.h"

#define DEFAULT_MEM "2G"

/* ---- where things are ---- */

const char *home(void)
{
	static char *h;

	if (!h) {
		const char *e = getenv("LINOXS_HOME");
		if (!(e && *e) && !getenv("HOME"))
			fail("neither LINOXS_HOME nor HOME is set");
		h = e && *e ? strdup(e) : xasprintf("%s/.linoxs", getenv("HOME"));
		mkdir(h, 0755);
		h = absolute(h);
		/* disk paths go on the kernel command line as ubd0d=FILE */
		if (strpbrk(h, " ,:"))
			fail("%s: must not contain spaces, commas or colons (set LINOXS_HOME)", h);
	}
	return h;
}

int good_name(const char *n)
{
	if (!isalnum((unsigned char)*n) || strlen(n) > 63)
		return 0;
	for (; *n; n++)
		if (!isalnum((unsigned char)*n) && !strchr("_.-", *n))
			return 0;
	return 1;
}

static char *dir_of(const char *name)
{
	return xasprintf("%s/envs/%s", home(), name);
}

static char *file_of(const char *name, const char *file)
{
	return xasprintf("%s/envs/%s/%s", home(), name, file);
}

int env_exists(const char *name)
{
	return good_name(name) && !access(file_of(name, "disk.ext4"), F_OK);
}

static void need(const char *name)
{
	if (!env_exists(name))
		fail("no environment called %s (see linoxs ls)", name);
}

static long long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* The environment's lock, or -1 if it is still held after WAIT_MS. */
static int lock(const char *name, int wait_ms)
{
	long long until = now_ms() + wait_ms;
	int fd = open(file_of(name, "lock"), O_RDWR | O_CREAT, 0600);

	if (fd < 0)
		fail("%s: %s", file_of(name, "lock"), strerror(errno));
	while (flock(fd, LOCK_EX | LOCK_NB)) {
		if (now_ms() >= until) {
			close(fd);
			return -1;
		}
		usleep(10000);
	}
	return fd;
}

/* bind or connect to the socket by a short relative name: socket paths are
 * limited to about 100 bytes. Returns the fd, or -1 with errno set. */
static int sock(const char *name, int serve)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "sock" };
	int s = socket(AF_UNIX, SOCK_STREAM, 0), here = open(".", O_RDONLY), err, big = SES_WINDOW;

	if (s < 0 || here < 0)
		fail("socket: %s", strerror(errno));
	fcntl(s, F_SETFD, FD_CLOEXEC);
	setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
	if (chdir(dir_of(name))) {
		err = -1;
	} else if (serve) {
		unlink("sock");
		mode_t m = umask(077);	/* whoever connects controls it */
		err = bind(s, (struct sockaddr *)&a, sizeof(a));
		umask(m);
		if (!err)
			err = listen(s, 64);
	} else {
		err = connect(s, (struct sockaddr *)&a, sizeof(a));
	}
	int e = errno;
	if (fchdir(here))
		fail("cannot return to the current directory: %s", strerror(errno));
	close(here);
	if (err) {
		close(s);
		errno = e;
		return -1;
	}
	return s;
}

/* ---- frames ---- */

static void put_frame(struct buf *b, uint32_t id, uint32_t type, uint32_t arg,
		      const void *p, size_t len)
{
	struct ses_frame f = { id, type, arg, (uint32_t)len };

	put(b, &f, sizeof(f));
	if (len)
		put(b, p, len);
}

static void eat(struct buf *b, size_t n)
{
	b->len -= n;
	memmove(b->s, b->s + n, b->len);
}

/* A complete frame at B's start at offset AT? */
static int get_frame(const struct buf *b, size_t at, struct ses_frame *f, char **p)
{
	if (b->len - at < sizeof(*f))
		return 0;
	memcpy(f, b->s + at, sizeof(*f));
	if (f->len > SES_MAX)
		return -1;
	if (b->len - at < sizeof(*f) + f->len)
		return 0;
	*p = b->s + at + sizeof(*f);
	return 1;
}

/* Read what there is: 1 got some, 0 nothing now, -1 end or error. */
static int fill(int fd, struct buf *b)
{
	static char tmp[65536];
	ssize_t n = read(fd, tmp, sizeof(tmp));

	if (n > 0) {
		put(b, tmp, (size_t)n);
		return 1;
	}
	return n < 0 && (errno == EAGAIN || errno == EINTR) ? 0 : -1;
}

static int flush_some(int fd, struct buf *b)
{
	while (b->len) {
		ssize_t n = write(fd, b->s, b->len);
		if (n < 0)
			return errno == EAGAIN || errno == EINTR ? 0 : -1;
		eat(b, (size_t)n);
	}
	return 0;
}

static void nonblock(int fd)
{
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

/* ---- the keeper ---- */

struct client {
	int fd;			/* -1: slot free */
	uint32_t id;		/* its program; 0: none */
	int waits_ready;	/* S_KEEP: tell it when init is up */
	struct buf in, out;
};

static struct client *clients;
static int nclients;

static struct client *client_of(uint32_t id)
{
	for (int i = 0; i < nclients; i++)
		if (clients[i].fd >= 0 && clients[i].id == id && id)
			return &clients[i];
	return NULL;
}

static void keeper(const char *name, int listener, const struct opts *o, struct buf *cmd)
	__attribute__((noreturn));
static void keeper(const char *name, int listener, const struct opts *o, struct buf *cmd)
{
	int to[2], from[2], big = SES_WINDOW;
	struct buf in = { 0 }, out = { 0 };

	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, to) || socketpair(AF_UNIX, SOCK_STREAM, 0, from))
		fail("socketpair: %s", strerror(errno));
	for (int i = 0; i < 2; i++) {
		int f[2] = { to[i], from[i] };
		for (int k = 0; k < 2; k++) {
			fcntl(f[k], F_SETFD, FD_CLOEXEC);
			setsockopt(f[k], SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
			setsockopt(f[k], SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
		}
	}
	pid_t vm = fork();
	if (vm < 0)
		fail("fork: %s", strerror(errno));
	if (vm == 0) {
		signal(SIGPIPE, SIG_DFL);
		signal(SIGINT, SIG_DFL);
		dup2(to[1], 0);
		dup2(from[1], 1);
		boot(cmd, o, 1);
	}
	close(to[1]);
	close(from[1]);
	nonblock(to[0]);
	nonblock(from[0]);
	nonblock(listener);

	long long began = now_ms(), kill_at = 0;
	int ready = 0, keep = 0, programs = 0, used = 0, stopping = 0, gone = 0;
	uint32_t next_id = 1;
	struct pollfd *pf = NULL;

	while (!gone) {
		/* After the last program; or if nobody came. */
		int idle = !programs && !keep && (used || now_ms() - began > 30000);
		if (idle && !stopping)
			stopping = 1;
		if (stopping == 1) {
			/* From here a new `run` waits for the lock and starts
			 * the environment afresh. */
			stopping = 2;
			unlink(file_of(name, "sock"));
			close(listener);
			listener = -1;
			put_frame(&out, 0, S_SHUTDOWN, 0, NULL, 0);
			kill_at = now_ms() + 15000;
		}
		if (kill_at && now_ms() > kill_at) {
			fprintf(stderr, "linoxs: the guest did not shut down; killed\n");
			kill(vm, SIGKILL);
			kill_at = 0;
		}

		int np = 3;
		pf = realloc(pf, (size_t)(np + nclients) * sizeof(*pf));
		pf[0] = (struct pollfd){ .fd = from[0], .events = POLLIN };
		pf[1] = (struct pollfd){ .fd = out.len ? to[0] : -1, .events = POLLOUT };
		pf[2] = (struct pollfd){ .fd = listener, .events = POLLIN };
		for (int i = 0; i < nclients; i++) {
			struct client *c = &clients[i];
			short ev = (out.len < 8 * SES_MAX ? POLLIN : 0) | (c->out.len ? POLLOUT : 0);
			pf[np++] = (struct pollfd){ .fd = ev ? c->fd : -1, .events = ev };
		}
		int polled = nclients;
		if (poll(pf, (nfds_t)np, kill_at || !used ? 500 : -1) < 0)
			continue;

		/* the guest */
		if (pf[0].revents) {
			if (fill(from[0], &in) < 0)
				gone = 1;
			struct ses_frame f;
			size_t at = 0;
			char *p;
			while (get_frame(&in, at, &f, &p) > 0) {
				at += sizeof(f) + f.len;
				struct client *c = client_of(f.id);
				if (f.type == S_READY) {
					ready = 1;
					for (int i = 0; i < nclients; i++)
						if (clients[i].fd >= 0 && clients[i].waits_ready)
							put_frame(&clients[i].out, 0, S_READY, 0, NULL, 0);
					continue;
				}
				if (f.type == S_EXIT)
					programs--;
				if (c) {
					put_frame(&c->out, 0, f.type, f.arg, p, f.len);
					if (f.type == S_EXIT)
						c->id = 0;
				}
			}
			eat(&in, at);
		}

		/* the clients */
		for (int i = 0; i < polled; i++) {
			struct client *c = &clients[i];
			int lost = 0;
			if (c->fd < 0 || !(pf[3 + i].revents))
				continue;
			if (pf[3 + i].revents & (POLLIN | POLLHUP | POLLERR))
				lost = fill(c->fd, &c->in) < 0;
			struct ses_frame f;
			size_t at = 0;
			char *p;
			int g;
			while ((g = get_frame(&c->in, at, &f, &p)) > 0) {
				at += sizeof(f) + f.len;
				switch (f.type) {
				case S_OPEN:
					if (c->id || stopping)
						break;
					c->id = next_id++;
					programs++;
					used = 1;
					put_frame(&out, c->id, S_OPEN, f.arg, p, f.len);
					break;
				case S_KEEP:
					keep = used = 1;
					c->waits_ready = 1;
					if (ready)
						put_frame(&c->out, 0, S_READY, 0, NULL, 0);
					break;
				case S_STOP:
					if (!stopping)
						stopping = 1;
					break;
				case S_INFO: {
					struct ses_info inf = { vm, programs, keep };
					put_frame(&c->out, 0, S_INFO, 0, &inf, sizeof(inf));
					break;
				}
				case S_DATA: case S_EOF: case S_WINDOW: case S_SIGNAL: case S_SIZE:
					if (c->id)
						put_frame(&out, c->id, f.type, f.arg, p, f.len);
					break;
				}
			}
			eat(&c->in, at);
			if (g < 0 || lost) {
				if (c->id)	/* its program gets SIGHUP */
					put_frame(&out, c->id, S_CLOSE, 0, NULL, 0);
				close(c->fd);
				free(c->in.s);
				free(c->out.s);
				*c = (struct client){ .fd = -1 };
			}
		}

		if (pf[2].revents && listener >= 0) {
			int s = accept(listener, NULL, NULL), i;
			if (s >= 0) {
				for (i = 0; i < nclients && clients[i].fd >= 0; i++)
					;
				if (i == nclients) {
					clients = realloc(clients, (size_t)++nclients * sizeof(*clients));
					if (!clients)
						fail("out of memory");
				}
				clients[i] = (struct client){ .fd = s };
				fcntl(s, F_SETFD, FD_CLOEXEC);
				setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
				nonblock(s);
				put_frame(&clients[i].out, 0, S_HELLO, 0, NULL, 0);
			}
		}

		if (flush_some(to[0], &out) < 0)
			out.len = 0;	/* the VM has gone; from[0] will say so */
		for (int i = 0; i < nclients; i++)
			if (clients[i].fd >= 0 && clients[i].out.len)
				flush_some(clients[i].fd, &clients[i].out);
	}

	/* The VM has gone. Tell whoever was still using it. */
	int st = 0;
	waitpid(vm, &st, 0);
	if (listener >= 0)
		unlink(file_of(name, "sock"));
	char text[4096] = "";
	if (!ready) {
		FILE *l = fopen(file_of(name, "log"), "r");
		size_t n = l ? fread(text, 1, sizeof(text) - 1, l) : 0;
		text[n] = 0;
		if (!n)
			snprintf(text, sizeof(text), "linoxs: %s did not start\n", name);
	} else if (stopping) {
		snprintf(text, sizeof(text), "linoxs: %s was stopped\n", name);
	} else {
		snprintf(text, sizeof(text), "linoxs: %s ended unexpectedly; its messages are in %s\n",
			 name, file_of(name, "log"));
	}
	for (int i = 0; i < nclients; i++) {
		struct client *c = &clients[i];
		if (c->fd < 0)
			continue;
		if (c->id || (c->waits_ready && !ready))
			put_frame(&c->out, 0, S_FAIL, 0, text, strlen(text));
		struct timeval tv = { .tv_sec = 2 };
		fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) & ~O_NONBLOCK);
		setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		flush_some(c->fd, &c->out);
	}
	exit(0);
}

/* The kernel command line of an environment's VM. */
static void env_cmdline(struct buf *cmd, const char *name, const struct opts *o, struct locks *locks)
{
	struct list vabs = { 0 }, host = { 0 };

	volumes(&o->vols, &vabs);
	kernel_words(cmd, o->mem ? o->mem : DEFAULT_MEM, o->cpus);
	puts_(cmd, " con=null ssl=null con0=null,null LINOXS_HOSTFD=0,1,2 LINOXS_SESSIONS=1");
	puts_(cmd, o->debug ? " LINOXS_DEBUG=1" : " quiet console=tty1");
	/* d: plain data, not a UML copy-on-write file. Without c, the kernel
	 * takes its own lock on the file too. */
	puts_(cmd, xasprintf(" ubd0d=%s LINOXS_ROOTDEV=/dev/ubda LINOXS_ROOTRW=1",
			     file_of(name, "disk.ext4")));
	add(&host, o->hostname ? o->hostname : name);
	put_list(cmd, "LINOXS_NAME", &host);
	attach_volumes(&vabs, cmd, locks);
	put_list(cmd, "LINOXS_VOL", &vabs);
	put_list(cmd, "LINOXS_HOSTS", &o->hosts);
	put_settings(cmd, o);
}

/* Start NAME's keeper, which owns LOCK_FD from now on. */
static void launch(const char *name, const struct opts *o, int lock_fd)
{
	struct buf cmd = { 0 };
	struct locks vol;

	env_cmdline(&cmd, name, o, &vol);	/* may fail: while we have the terminal */
	int listener = sock(name, 1);
	if (listener < 0)
		fail("%s: %s", file_of(name, "sock"), strerror(errno));
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0) {
		/* Nothing of the caller's may stay open: its terminal, or a
		 * pipe whose reader waits for the end. The lock stays. */
		int null = open("/dev/null", O_RDWR);
		int log = open(file_of(name, "log"), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0600);
		setsid();
		if (fork())
			_exit(0);
		dup2(null, 0);
		dup2(log >= 0 ? log : null, 1);
		dup2(log >= 0 ? log : null, 2);
		for (int fd = 3; fd < 256; fd++) {
			int keep = fd == lock_fd || fd == listener;
			for (int i = 0; i < vol.n; i++)
				keep |= fd == vol.fd[i];
			if (!keep)
				close(fd);
		}
		if (chdir("/"))
			_exit(1);
		keeper(name, listener, o, &cmd);
	}
	close(listener);
	close(lock_fd);
	for (int i = 0; i < vol.n; i++)
		close(vol.fd[i]);
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

/* A served connection to NAME's keeper, starting one with O if there is
 * none (O NULL: return -1 then). *STARTED says which it was. */
static int reach(const char *name, const struct opts *o, int *started)
{
	long long until = now_ms() + 30000;

	*started = 0;
	while (1) {
		int s = sock(name, 0);
		if (s >= 0) {
			/* It may be closing down: then it never says hello. */
			struct ses_frame f;
			if (recv(s, &f, sizeof(f), MSG_WAITALL) == sizeof(f) && f.type == S_HELLO)
				return s;
			close(s);
		}
		int l = lock(name, 0);
		if (l >= 0 && !o) {
			close(l);
			return -1;
		}
		if (l >= 0) {
			launch(name, o, l);
			*started = 1;
			continue;
		}
		if (now_ms() > until)
			fail("%s is busy and does not answer; its messages are in %s",
			     name, file_of(name, "log"));
		usleep(10000);
	}
}

/* ---- the client ---- */

static int sig_pipe[2];
static struct termios saved_tio;
static int tio_saved;

static void on_signal(int sig)
{
	int e = errno;
	char c = (char)sig;

	(void)!write(sig_pipe[1], &c, 1);
	errno = e;
}

static void restore_tty(void)
{
	if (tio_saved)
		tcsetattr(0, TCSADRAIN, &saved_tio);
	tio_saved = 0;
}

static void send_all(int s, struct buf *b)
{
	size_t at = 0;

	while (at < b->len) {
		ssize_t n = write(s, b->s + at, b->len - at);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			break;		/* the reading side will see the end */
		at += (size_t)n;
	}
	b->len = 0;
}

static void write_out(int fd, const char *p, size_t n)
{
	while (n) {
		ssize_t r = write(fd, p, n);
		if (r < 0 && errno == EAGAIN) {
			struct pollfd w = { .fd = fd, .events = POLLOUT };
			poll(&w, 1, -1);
			continue;
		}
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			return;
		p += r;
		n -= (size_t)r;
	}
}

static void put_size(struct buf *b)
{
	struct winsize w;

	if (!ioctl(1, TIOCGWINSZ, &w))
		put_frame(b, 0, S_SIZE, (uint32_t)w.ws_row << 16 | w.ws_col, NULL, 0);
}

/* Run one program (REQUEST: an S_OPEN payload) and return its status. */
static int attend(int s, const struct buf *request)
{
	int tty = isatty(0) && isatty(1), in_open = 1, status = -1;
	uint32_t credit = SES_WINDOW;
	struct buf out = { 0 }, in = { 0 };
	static const int sigs[] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };

	if (pipe(sig_pipe))
		fail("pipe: %s", strerror(errno));
	nonblock(sig_pipe[0]);
	nonblock(sig_pipe[1]);
	struct sigaction sa = { .sa_handler = on_signal, .sa_flags = SA_RESTART };
	for (size_t i = 0; i < sizeof(sigs) / sizeof(*sigs); i++)
		sigaction(sigs[i], &sa, NULL);
	put_frame(&out, 0, S_OPEN, tty ? SES_TTY | (isatty(2) ? SES_TTY_ERR : 0) : 0,
		  request->s, request->len);
	if (tty) {
		put_size(&out);
		sigaction(SIGWINCH, &sa, NULL);
		if (!tcgetattr(0, &saved_tio)) {
			struct termios raw = saved_tio;
			tio_saved = 1;
			atexit(restore_tty);
			cfmakeraw(&raw);
			tcsetattr(0, TCSADRAIN, &raw);
		}
	}
	send_all(s, &out);

	while (status < 0) {
		struct pollfd pf[3] = {
			{ .fd = s, .events = POLLIN },
			{ .fd = sig_pipe[0], .events = POLLIN },
			{ .fd = in_open && credit ? 0 : -1, .events = POLLIN },
		};
		if (poll(pf, 3, -1) < 0)
			continue;
		if (pf[1].revents) {
			char c;
			while (read(sig_pipe[0], &c, 1) == 1) {
				if (c == SIGWINCH)
					put_size(&out);
				else	/* same numbers on Linux */
					put_frame(&out, 0, S_SIGNAL, (uint32_t)c, NULL, 0);
			}
		}
		if (pf[2].revents) {
			static char b[SES_CHUNK];
			ssize_t n = read(0, b, credit < sizeof(b) ? credit : sizeof(b));
			if (n > 0) {
				credit -= (uint32_t)n;
				put_frame(&out, 0, S_DATA, 0, b, (size_t)n);
			} else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
				in_open = 0;
				put_frame(&out, 0, S_EOF, 0, NULL, 0);
			}
		}
		if (pf[0].revents) {
			int end = fill(s, &in) < 0;
			struct ses_frame f;
			size_t at = 0;
			char *p;
			while (status < 0 && get_frame(&in, at, &f, &p) > 0) {
				at += sizeof(f) + f.len;
				uint32_t n = f.len;
				if (f.type == S_DATA && (f.arg == 1 || f.arg == 2)) {
					write_out((int)f.arg, p, f.len);
					put_frame(&out, 0, S_WINDOW, f.arg, &n, sizeof(n));
				} else if (f.type == S_WINDOW && f.len == sizeof(n)) {
					memcpy(&n, p, sizeof(n));
					credit += n;
				} else if (f.type == S_EXIT) {
					status = (int)f.arg;
				} else if (f.type == S_FAIL) {
					restore_tty();
					fwrite(p, 1, f.len, stderr);
					status = 125;
				}
			}
			eat(&in, at);
			if (end && status < 0) {
				restore_tty();
				fprintf(stderr, "linoxs: lost contact with the environment\n");
				status = 125;
			}
		}
		if (status < 0)
			send_all(s, &out);
	}
	/* Signals are ours again: restoring the terminal waits until it has
	 * taken all output, which may be never. */
	for (size_t i = 0; i < sizeof(sigs) / sizeof(*sigs); i++)
		signal(sigs[i], SIG_DFL);
	restore_tty();
	return status;
}

/* ---- commands ---- */

/* create's options, as run parses them */
static void saved_options(const char *name, struct opts *o)
{
	FILE *f = fopen(file_of(name, "options"), "r");
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	struct list w = { 0 };

	if (!f)
		return;
	while ((n = getline(&line, &cap, f)) > 0) {
		if (line[n - 1] == '\n')
			line[n - 1] = 0;
		add(&w, strdup(line));
	}
	free(line);
	fclose(f);
	if (w.n && parse(o, w.n, (char **)w.v) != w.n)
		fail("%s: unexpected word %s", file_of(name, "options"), w.v[parse(o, w.n, (char **)w.v)]);
}

static void field(struct buf *b, char kind, const char *s)
{
	put(b, &kind, 1);
	put(b, s, strlen(s) + 1);
}

/* Inside, a full Mac disk is only an I/O error, and then a read-only disk. */
static void warn_if_full(void)
{
	struct statfs st;

	if (!statfs(home(), &st) && (long long)st.f_bavail * st.f_bsize < 256LL << 20)
		fprintf(stderr, "linoxs: the Mac's disk is full (%s left): programs may get I/O errors or a "
			"read-only disk. Make room, then linoxs stop the environment and start it again.\n",
			size_text((long long)st.f_bavail * st.f_bsize));
}

int env_run(const char *name, const struct opts *given, int nopts, char **optv,
	    int argc, char **argv)
{
	struct opts o = { 0 };
	struct list ep = { 0 }, cmd = { 0 }, args = { 0 }, envv = { 0 };
	struct buf req = { 0 };
	int started;

	need(name);
	saved_options(name, &o);
	parse(&o, nopts, optv);		/* run's own come after, and win */
	if (o.rm)
		fail("--rm is for images; an environment is removed with linoxs rm %s", name);

	/* Only as docker start: with no PROGRAM, the image's own. With one,
	 * it runs by itself, as docker exec does. */
	if (o.entrypoint) {
		if (*o.entrypoint)
			add(&args, o.entrypoint);
	} else if (!argc) {
		read_args(file_of(name, "entrypoint"), &ep);
		read_args(file_of(name, "cmd"), &cmd);
		for (int i = 0; i < ep.n; i++)
			add(&args, ep.v[i]);
		for (int i = 0; i < cmd.n; i++)
			add(&args, cmd.v[i]);
	}
	for (int i = 0; i < argc; i++)
		add(&args, argv[i]);
	if (!args.n)
		fail("no program given, and the image has no command");

	env_set(&envv, "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "");
	if (getenv("TERM") && isatty(1))
		env_set(&envv, xasprintf("TERM=%s", getenv("TERM")), "");
	if (!access(file_of(name, "env"), F_OK))
		env_file(&envv, file_of(name, "env"));
	for (int i = 0; i < o.env_files.n; i++)
		env_file(&envv, o.env_files.v[i]);
	for (int i = 0; i < o.env.n; i++)
		env_set(&envv, o.env.v[i], "--env");

	const char *user = o.user ? o.user : read_line(file_of(name, "user"));
	const char *dir = o.workdir ? o.workdir : read_line(file_of(name, "workdir"));
	for (int i = 0; i < args.n; i++)
		field(&req, 'A', args.v[i]);
	for (int i = 0; i < envv.n; i++)
		field(&req, 'E', envv.v[i]);
	field(&req, 'U', user ? user : "");
	field(&req, 'W', dir ? dir : "");
	if (req.len > SES_MAX)
		fail("arguments and environment too long (%zu bytes, max %d)", req.len, SES_MAX);

	int s = reach(name, &o, &started);
	if (!started && (given->vols.n || given->ports.n || given->mem || given->no_net || given->set.n))
		fail("%s is already running: -v, -p, -m, --no-net and settings apply only when it "
		     "starts (linoxs stop %s first, or give them to linoxs create)", name, name);
	int status = attend(s, &req);
	warn_if_full();
	return status;
}

/* NAME, with options before or after it. */
static const char *name_and_options(int argc, char **argv, struct opts *o, const char *use)
{
	const char *name = NULL;
	int i = o ? parse(o, argc, argv) : 0;

	if (i < argc)
		name = argv[i++];
	if (o && i < argc)
		i += parse(o, argc - i, argv + i);
	if (!name || i != argc)
		fail("usage: linoxs %s", use);
	return name;
}

static void copy_file(const char *from, const char *to)
{
	if (clonefile(from, to, 0) && errno != ENOENT)
		fail("%s: %s", to, strerror(errno));
}

/* What belongs to an environment that does not run. The image's name is last
 * in a backup: with it, all of it is there. */
const char *const env_files[] = { "disk.ext4", "env", "workdir", "user", "entrypoint",
	"cmd", "options", "image", NULL };

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

/* Remove an environment's directory, without following links. */
static void remove_dir(const char *dir)
{
	if (nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS))
		fail("%s: %s", dir, strerror(errno));
}

static char *making;		/* a half-made environment, removed if we fail */

static void unmake(void)
{
	if (making) {
		char *d = making;
		making = NULL;
		remove_dir(d);
	}
}

/* Remove what commands that were killed have left: .new-PID, .old-PID-N. */
static void sweep(void)
{
	struct dirent *e;
	DIR *d = opendir(xasprintf("%s/envs", home()));

	while (d && (e = readdir(d))) {
		int pid = 0;

		if ((sscanf(e->d_name, ".new-%d", &pid) == 1 || sscanf(e->d_name, ".old-%d", &pid) == 1) &&
		    pid > 0 && kill(pid, 0) && errno == ESRCH)
			remove_dir(dir_of(e->d_name));
	}
	if (d)
		closedir(d);
}

/* A new directory for an environment; it goes if we fail before env_named. */
char *env_new_dir(void)
{
	mkdir(xasprintf("%s/envs", home()), 0755);
	sweep();
	char *tmp = xasprintf("%s/envs/.new-%d", home(), (int)getpid());
	if (mkdir(tmp, 0700))
		fail("%s: %s", tmp, strerror(errno));
	making = tmp;
	atexit(unmake);
	return tmp;
}

/* The directory is complete: it becomes the environment NAME. */
void env_named(char *tmp, const char *name)
{
	if (renamex_np(tmp, dir_of(name), RENAME_EXCL))
		fail("%s: %s", name, errno == EEXIST ? "already exists" : strerror(errno));
	making = NULL;
}

void env_free_name(const char *name)
{
	if (!good_name(name))
		fail("%s: a name has letters, digits, '_', '.' and '-', and starts with a letter or digit", name);
	if (env_exists(name))
		fail("%s already exists", name);
}

int env_lock(const char *name)
{
	need(name);
	int l = lock(name, 1000);
	if (l < 0)
		fail("%s is running (linoxs stop %s first)", name, name);
	return l;
}

/* A SIZE such as 100G, in bytes. */
long long size_option(const char *s, long long min)
{
	char *end;
	double v = strtod(s, &end);

	switch (toupper((unsigned char)*end)) {
	case 'T': v *= 1024;	/* fall through */
	case 'G': v *= 1 << 30; break;
	case 'M': v *= 1 << 20; break;
	default: fail("--size %s: want e.g. 100G", s);
	}
	if (end[1] || v < (double)min || v > 1e13)
		fail("--size %s: want %lldM to 9T", s, (min + (1 << 20) - 1) >> 20);
	return (long long)v & ~0xfffffLL;
}

void prepare_disk(const char *mode, const char *disk)
{
	char *self = xasprintf("%s/linoxs", exe_dir());
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);
		dup2(null, 0);
		dup2(2, 1);
		execl(self, self, "run", "--no-net", "--no-cwd", "--root",
		      xasprintf("%s/../guest/unpack-root", exe_dir()), "--disk", disk,
		      "linoxs-unpack", mode, "/dev/ubda", (char *)NULL);
		_exit(125);
	}
	int status;
	void (*old)(int) = signal(SIGINT, SIG_IGN);	/* ends the child, and we clean up */
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	signal(SIGINT, old);
	if (status)
		fail("preparing the disk failed");
}

static void save(FILE *f, const char *opt, const char *v)
{
	if (strchr(v, '\n'))
		fail("%s: a line break cannot be saved", opt);
	fprintf(f, "%s\n%s\n", opt, v);
}

int env_create(int argc, char **argv)
{
	struct opts o = { 0 };
	const char *name = name_and_options(argc, argv, &o,
		"create NAME --image IMAGE [--size SIZE] [OPTIONS]");

	env_free_name(name);
	if (!o.image)
		fail("create needs --image IMAGE");
	if (o.root || o.disk || o.rm)
		fail("--root, --disk and --rm are not for create");

	/* Check everything before the long part. */
	struct list vabs = { 0 }, envv = { 0 };
	volumes(&o.vols, &vabs);
	for (int i = 0; i < o.env_files.n; i++)
		env_file(&envv, o.env_files.v[i]);
	for (int i = 0; i < o.env.n; i++)
		env_set(&envv, o.env.v[i], "--env");
	char *img = image_dir(o.image);

	char *tmp = env_new_dir();
	static const char *const conf[] = { "env", "workdir", "user", "entrypoint", "cmd" };
	for (size_t i = 0; i < sizeof(conf) / sizeof(*conf); i++)
		copy_file(xasprintf("%s/%s", img, conf[i]), xasprintf("%s/%s", tmp, conf[i]));

	FILE *f = fopen(xasprintf("%s/image", tmp), "w");
	if (!f || fprintf(f, "%s\n", o.image) < 0 || fclose(f))
		fail("%s: %s", tmp, strerror(errno));
	f = fopen(xasprintf("%s/options", tmp), "w");
	if (!f)
		fail("%s: %s", tmp, strerror(errno));
	for (int i = 0; i < vabs.n; i++) {
		if (is_named(vabs.v[i]))
			volume_make(strndup(vabs.v[i], strcspn(vabs.v[i], ":")), NULL);
		save(f, "-v", vabs.v[i]);
	}
	for (int i = 0; i < o.ports.n; i++)
		save(f, "-p", o.ports.v[i]);
	for (int i = 0; i < envv.n; i++)
		save(f, "-e", envv.v[i]);
	for (int i = 0; i < o.hosts.n; i++)
		save(f, "--add-host", o.hosts.v[i]);
	if (o.hostname)
		save(f, "--hostname", o.hostname);
	if (o.user)
		save(f, "-u", o.user);
	if (o.workdir)
		save(f, "-w", o.workdir);
	if (o.entrypoint)
		save(f, "--entrypoint", o.entrypoint);
	if (o.mem)
		save(f, "-m", o.mem);
	if (o.cpus)
		save(f, "--cpus", o.cpus);
	if (o.no_net)
		fputs("--no-net\n", f);
	for (int i = 0; i < o.set.n; i++) {
		char *opt = xasprintf("--%s", o.set.v[i]), *v = strchr(opt, '=');

		*v++ = 0;
		if (!strcmp(opt, "--read-only"))
			fputs("--read-only\n", f);
		else
			save(f, opt, !strcmp(v, "max") ? "-1" : v);
	}
	if (fclose(f))
		fail("%s: %s", tmp, strerror(errno));

	/*
	 * The disk: a clone of the image's, which shares its blocks with it on
	 * the Mac until either changes. A guest then gives it what an image
	 * does not need: a journal, so that a killed VM leaves it consistent,
	 * and room (linoxs-unpack --writable).
	 */
	char *disk = xasprintf("%s/disk.ext4", tmp);
	struct stat st;
	if (clonefile(xasprintf("%s/rootfs.ext4", img), disk, 0) || chmod(disk, 0600) || stat(disk, &st))
		fail("%s: %s", disk, strerror(errno));
	if (o.size) {
		if (truncate(disk, (off_t)size_option(o.size, (long long)st.st_size)))
			fail("%s: %s", disk, strerror(errno));
	}
	prepare_disk("--writable", disk);
	env_named(tmp, name);
	fprintf(stderr, "linoxs: created %s from %s\n", name, o.image);
	return 0;
}

int env_shell(int argc, char **argv)
{
	struct opts o = { 0 };
	int n = parse(&o, argc, argv);
	static char *sh[] = { "/bin/sh", "-c", "command -v bash >/dev/null && exec bash; exec sh" };

	if (n != argc - 1)
		fail("usage: linoxs shell [OPTIONS] NAME");
	return env_run(argv[n], &o, n, argv, 3, sh);
}

int env_start(int argc, char **argv)
{
	struct opts given = { 0 }, o = { 0 };
	const char *name = name_and_options(argc, argv, &given, "start NAME");
	struct buf b = { 0 };
	struct ses_frame f;
	int started;

	need(name);
	saved_options(name, &o);
	int n = parse(&o, argc, argv);
	parse(&o, argc - n - 1, argv + n + 1);
	int s = reach(name, &o, &started);
	if (!started && (given.vols.n || given.ports.n || given.mem || given.cpus || given.no_net))
		fail("%s is already running: linoxs stop %s first", name, name);
	put_frame(&b, 0, S_KEEP, 0, NULL, 0);
	send_all(s, &b);
	if (recv(s, &f, sizeof(f), MSG_WAITALL) != sizeof(f))
		fail("%s stopped while starting", name);
	if (f.type == S_FAIL && f.len < 65536) {
		char *t = calloc(1, f.len + 1);
		recv(s, t, f.len, MSG_WAITALL);
		fputs(t, stderr);
		return 125;
	}
	return 0;
}

int env_stop(int argc, char **argv)
{
	int bad = 0, started;

	if (!argc)
		fail("usage: linoxs stop NAME...");
	for (int i = 0; i < argc; i++) {
		need(argv[i]);
		int s = reach(argv[i], NULL, &started);
		if (s < 0) {
			fprintf(stderr, "linoxs: %s is not running\n", argv[i]);
			continue;
		}
		struct buf b = { 0 };
		char c[256];
		put_frame(&b, 0, S_STOP, 0, NULL, 0);
		send_all(s, &b);
		while (read(s, c, sizeof(c)) > 0)
			;
		close(s);
		int l = lock(argv[i], 5000);	/* its ports are free too, then */
		if (l < 0) {
			fprintf(stderr, "linoxs: %s is still stopping\n", argv[i]);
			bad = 1;
		} else {
			close(l);
		}
	}
	return bad;
}

/* Bytes that FILE does not share with a clone (macOS 10.15+), else all. */
long long own_bytes(const char *file)
{
	struct attrlist al = { .bitmapcount = ATTR_BIT_MAP_COUNT, .forkattr = ATTR_CMNEXT_PRIVATESIZE };
	struct __attribute__((packed)) { uint32_t len; off_t size; } r = { 0 };
	struct stat st;

	if (!getattrlist(file, &al, &r, sizeof(r), FSOPT_ATTR_CMN_EXTENDED) && r.len >= sizeof(r))
		return r.size;
	return stat(file, &st) ? 0 : (long long)st.st_blocks * 512;
}

const char *size_text(long long n)
{
	return n >= 1LL << 30 ? xasprintf("%.1fG", (double)n / (1LL << 30)) :
		xasprintf("%lldM", (n + (1 << 19)) >> 20);
}

static int by_name(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int env_ls(int argc, char **argv)
{
	struct list names = { 0 };
	struct dirent *e;
	DIR *d = opendir(xasprintf("%s/envs", home()));

	(void)argv;
	if (argc)
		fail("usage: linoxs ls");
	while (d && (e = readdir(d)))
		if (env_exists(e->d_name))
			add(&names, strdup(e->d_name));
	if (names.n)
		qsort(names.v, (size_t)names.n, sizeof(*names.v), by_name);
	printf("%-20s %-28s %-22s %8s %8s\n", "NAME", "IMAGE", "STATUS", "MEMORY", "DISK");
	for (int i = 0; i < names.n; i++) {
		const char *n = names.v[i], *img = read_line(file_of(n, "image"));
		const char *status = "stopped", *mem = "-";
		int s = sock(n, 0);
		struct { struct ses_frame f; } hello;
		struct { struct ses_frame f; struct ses_info i; } inf;
		struct buf b = { 0 };
		struct timeval tv = { .tv_sec = 2 };

		if (s >= 0) {
			setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
			put_frame(&b, 0, S_INFO, 0, NULL, 0);
			signal(SIGPIPE, SIG_IGN);
			send_all(s, &b);
			if (recv(s, &hello, sizeof(hello), MSG_WAITALL) == sizeof(hello) &&
			    recv(s, &inf, sizeof(inf), MSG_WAITALL) == sizeof(inf) && inf.f.type == S_INFO) {
				struct rusage_info_v4 ru;
				status = xasprintf("running, %d program%s", inf.i.programs,
						   inf.i.programs == 1 ? "" : "s");
				if (!proc_pid_rusage(inf.i.vm_pid, RUSAGE_INFO_V4, (rusage_info_t *)&ru))
					mem = size_text((long long)ru.ri_phys_footprint);
			}
			close(s);
		}
		printf("%-20s %-28s %-22s %8s %8s\n", n, img ? img : "?", status, mem,
		       size_text(own_bytes(file_of(n, "disk.ext4"))));
	}
	return 0;
}

const char *volume_users(const char *volume)
{
	struct dirent *e;
	const char *users = "";
	size_t len = strlen(volume);
	DIR *d = opendir(xasprintf("%s/envs", home()));

	while (d && (e = readdir(d))) {
		char line[8192];
		int value = 0, found = 0;
		FILE *f = env_exists(e->d_name) ? fopen(file_of(e->d_name, "options"), "r") : NULL;

		while (f && fgets(line, sizeof(line), f)) {
			found |= value && !strncmp(line, volume, len) && line[len] == ':';
			value = !strcmp(line, "-v\n");
		}
		if (f)
			fclose(f);
		if (found)
			users = xasprintf("%s%s%s", users, *users ? ", " : "", e->d_name);
	}
	if (d)
		closedir(d);
	return users;
}

int env_rm(int argc, char **argv)
{
	if (!argc)
		fail("usage: linoxs rm NAME...");
	for (int i = 0; i < argc; i++)
		need(argv[i]);
	for (int i = 0; i < argc; i++) {
		int l = env_lock(argv[i]);
		/* Out of sight first, so that no run can find half of it. */
		char *old = xasprintf("%s/envs/.old-%d-%d", home(), (int)getpid(), i);
		if (rename(dir_of(argv[i]), old))
			fail("%s: %s", argv[i], strerror(errno));
		remove_dir(old);
		close(l);
		fprintf(stderr, "linoxs: removed %s\n", argv[i]);
	}
	return 0;
}

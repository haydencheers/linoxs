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
 *   ssh          there if it has an SSH server (ssh.c)
 *   person       its ordinary user, NAME:UID, whom the guest makes when first
 *                needed (guest/init/person.c); gui's default
 *   lock         held (flock) by everything that belongs to a running VM
 *   sock         the keeper's socket, while it runs
 *   log          the keeper's, kernel's and init's messages from this start
 *   apps         its programs' Mac apps (window/app.m)
 *   mac-apps     where linoxs apps has put them (apps.c)
 * and a container (decision 0012), which is an environment with a main
 * program, also:
 *   id           64 hex digits, then when it was made; says that it is one
 *   stopsignal   the image's
 *   state        when the main program started and ended, its exit status
 *   output       what it wrote (struct out_head); output.1, .2...: older,
 *                with --log-opt max-size and max-file
 *   ports        where its published ports are on the Mac, while it runs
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
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <sys/mman.h>
#include <poll.h>
#include <pwd.h>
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
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "../guest/init/windows.h"
#include "env.h"
#include "json.h"

#define DEFAULT_MEM "2G"

/* ---- where things are ---- */

/* The Mac user's home folder, as realpath() gives it (not $HOME, which a
 * tool may have changed) */
const char *mac_home(void)
{
	static char *h;

	if (!h) {
		struct passwd *pw = getpwuid(getuid());
		h = realpath(pw && pw->pw_dir ? pw->pw_dir : "/", NULL);
		if (!h)
			h = strdup(pw && pw->pw_dir ? pw->pw_dir : "/");
	}
	return h;
}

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

char *dir_of(const char *name)
{
	return xasprintf("%s/envs/%s", home(), name);
}

char *file_of(const char *name, const char *file)
{
	return xasprintf("%s/envs/%s/%s", home(), name, file);
}

int env_exists(const char *name)
{
	return good_name(name) && !access(file_of(name, "disk.ext4"), F_OK);
}

void need(const char *name)
{
	if (!env_exists(name))
		fail("no environment called %s (see linoxs ls)", name);
}

long long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

long long wall_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_REALTIME, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

int is_container(const char *name)
{
	return !access(file_of(name, "id"), F_OK);
}

/* Is it running, or being changed? */
int is_up(const char *name)
{
	int fd = open(file_of(name, "lock"), O_RDONLY | O_CLOEXEC), busy;

	if (fd < 0)
		return 0;
	busy = flock(fd, LOCK_SH | LOCK_NB) != 0;
	close(fd);
	return busy;
}

struct state get_state(const char *name)
{
	struct state st = { 0 };
	FILE *f = fopen(file_of(name, "state"), "r");

	if (f) {
		if (fscanf(f, "started %lld\nfinished %lld\nstatus %d", &st.started, &st.finished, &st.status) < 1)
			st.started = 0;
		fclose(f);
	}
	return st;
}

static void put_state(const char *name, const struct state *st)
{
	char *tmp = file_of(name, "state.new");
	FILE *f = fopen(tmp, "w");

	if (!f)
		return;
	fprintf(f, "started %lld\n", st->started);
	if (st->finished)
		fprintf(f, "finished %lld\nstatus %d\n", st->finished, st->status);
	if (!fclose(f))
		rename(tmp, file_of(name, "state"));
}

/* The environment's lock, or -1 if it is still held after WAIT_MS. */
int lock(const char *name, int wait_ms)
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
	int s = socket(AF_UNIX, SOCK_STREAM, 0), here = open(".", O_RDONLY), err, big = SES_WINDOW, on = 1;

	if (s < 0 || here < 0)
		fail("socket: %s", strerror(errno));
	fcntl(s, F_SETFD, FD_CLOEXEC);
	setsockopt(s, SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
	/* A keeper may go while we write to it: that must not kill us. */
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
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

void put_frame(struct buf *b, uint32_t id, uint32_t type, uint32_t arg,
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
	int waits_end;		/* S_WAIT */
	int quiet;		/* SES_QUIET: hears of the start, not of output */
	uint32_t owed[3];	/* output sent to it and not yet reported used */
	struct buf in, out;
};

static struct client *clients;
static int nclients;

/* A container's main program */
static struct {
	uint32_t id;		/* 0: not asked for yet */
	int running, hold_in, output, keep;
	int cannot;		/* exit status, if it could not be run */
	long long kill_at;
	struct state st;
	char first[4096];	/* its first output: says why it cannot run */
	size_t nfirst;
} mainp = { .output = -1 };

/* --log-driver and --log-opt of the container the keeper is for */
static struct { int none, files; long long max; } logc;

void log_config(const struct opts *o, int *none, long long *max, int *files)
{
	*none = o->log_driver && !strcmp(o->log_driver, "none");
	/* docker's local driver keeps 5 of 20 MB unless told otherwise */
	int local = o->log_driver && !strcmp(o->log_driver, "local");
	*max = local ? 20LL << 20 : 0;
	*files = local ? 5 : 1;
	for (int i = 0; i < o->log_opts.n; i++) {
		const char *v = o->log_opts.v[i];
		if (!strncmp(v, "max-size=", 9))
			*max = log_size(v + 9);
		else if (!strncmp(v, "max-file=", 9))
			*files = atoi(v + 9);
	}
}

/* output is full: older ones move up, the oldest goes. With max-file 1, it
 * begins again. */
static void rotate_output(const char *name)
{
	char *path = file_of(name, "output");

	close(mainp.output);
	mainp.output = -1;
	if (logc.files <= 1) {
		(void)!truncate(path, 0);
		return;
	}
	unlink(xasprintf("%s.%d", path, logc.files - 1));
	for (int i = logc.files - 2; i >= 1; i--)
		rename(xasprintf("%s.%d", path, i), xasprintf("%s.%d", path, i + 1));
	rename(path, xasprintf("%s.1", path));
}

static void main_output(const char *name, uint32_t stream, const char *p, uint32_t len)
{
	size_t k = sizeof(mainp.first) - mainp.nfirst;

	if (k > len)
		k = len;
	memcpy(mainp.first + mainp.nfirst, p, k);
	mainp.nfirst += k;
	if (logc.none)
		return;
	while (len) {
		if (mainp.output < 0)
			mainp.output = open(file_of(name, "output"),
					    O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
		if (mainp.output < 0)
			return;
		off_t end = lseek(mainp.output, 0, SEEK_END);
		uint32_t n = len;
		/* --log-opt max-size: no file larger. A full one is moved away
		 * first; what is larger than a file goes into several. */
		if (logc.max > 0) {
			long long room = logc.max - (long long)end - (long long)sizeof(struct out_head);
			if (room < (long long)(n < 64 ? n : 64) && end > 0) {
				rotate_output(name);
				continue;
			}
			if (room < 64)
				room = 64;
			if ((long long)n > room)
				n = (uint32_t)room;
		}
		struct out_head h = { wall_ms(), stream, n };
		struct iovec v[2] = { { &h, sizeof(h) }, { (void *)p, n } };
		/* All or nothing: logs could not read on after half of one. */
		if (writev(mainp.output, v, 2) != (ssize_t)(sizeof(h) + n)) {
			(void)!ftruncate(mainp.output, end);
			return;
		}
		p += n;
		len -= n;
	}
}

/* What the program wrote has been used. */
static void ack(struct buf *out, uint32_t id, uint32_t stream, uint32_t n)
{
	if (n)
		put_frame(out, id, S_WINDOW, stream, &n, sizeof(n));
}

static struct client *client_of(uint32_t id)
{
	for (int i = 0; i < nclients; i++)
		if (clients[i].fd >= 0 && clients[i].id == id && id)
			return &clients[i];
	return NULL;
}

static void keeper(const char *name, int listener, const struct opts *o, struct buf *cmd)
	__attribute__((noreturn));
/* A descriptor that came over, or -1 */
int receive_fd(int s, int flags)
{
	union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c;
	char one;
	struct iovec v = { &one, 1 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
	int fd = -1;

	if (recvmsg(s, &m, flags) == 1 && CMSG_FIRSTHDR(&m) && c.h.cmsg_type == SCM_RIGHTS)
		memcpy(&fd, CMSG_DATA(&c.h), sizeof(fd));
	if (fd >= 0)
		fcntl(fd, F_SETFD, FD_CLOEXEC);
	return fd;
}

/* One byte, with FD if it is one */
void pass_fd(int s, int fd)
{
	union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c = { 0 };
	char one = 'M';
	struct iovec v = { &one, 1 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };

	if (fd >= 0) {
		m.msg_control = &c;
		m.msg_controllen = sizeof(c);
		c.h.cmsg_len = CMSG_LEN(sizeof(int));
		c.h.cmsg_level = SOL_SOCKET;
		c.h.cmsg_type = SCM_RIGHTS;
		memcpy(CMSG_DATA(&c.h), &fd, sizeof(fd));
	}
	sendmsg(s, &m, 0);
}

static int as_it_is(int ms)
{
	return ms;
}

/* ---- ports forwarded by themselves (plan R.2, guest/init/ports.c) ---- */

static int auto_ctl = -1;		/* to linoxs-net, which forwards them */
static struct list auto_on;		/* "PORT", forwarded now */

/* Is PORT one that -p publishes? Then it is there already. */
static int published_tcp(const struct opts *o, int port)
{
	for (int i = 0; i < o->ports.n; i++) {
		const char *p = o->ports.v[i], *slash = strchr(p, '/'), *colon = strrchr(p, ':');
		if (slash && strncmp(slash, "/tcp", 4))
			continue;
		if (atoi(colon ? colon + 1 : p) == port)
			return 1;
	}
	return 0;
}

static void auto_write(const char *name)
{
	char *path = file_of(name, "ports-auto"), *tmp = xasprintf("%s.new", path);
	FILE *f = fopen(tmp, "w");

	for (int i = 0; f && i < auto_on.n; i++)
		fprintf(f, "%s/tcp 127.0.0.1:%s\n", auto_on.v[i], auto_on.v[i]);
	if (f && !fclose(f))
		rename(tmp, path);
}

/* linoxs-net's answers: "ok PORT", "no PORT" (the Mac's is taken), "off PORT" */
static void auto_answers(const char *name)
{
	static char b[4096];
	static size_t n;
	ssize_t r;
	int changed = 0;

	while ((r = read(auto_ctl, b + n, sizeof(b) - 1 - n)) > 0) {
		n += (size_t)r;
		b[n] = 0;
		char *line = b, *end;
		while ((end = strchr(line, '\n'))) {
			*end = 0;
			char word[8];
			int port;
			if (sscanf(line, "%7s %d", word, &port) == 2) {
				char *p = xasprintf("%d", port);
				int at = -1;
				for (int i = 0; i < auto_on.n; i++)
					if (!strcmp(auto_on.v[i], p))
						at = i;
				if (!strcmp(word, "ok") && at < 0) {
					add(&auto_on, p);
					changed = 1;
				} else if (!strcmp(word, "off") && at >= 0) {
					auto_on.v[at] = auto_on.v[--auto_on.n];
					changed = 1;
				}
			}
			line = end + 1;
		}
		n -= (size_t)(line - b);
		memmove(b, line, n);
	}
	if (r == 0) {
		close(auto_ctl);
		auto_ctl = -1;
	}
	if (changed)
		auto_write(name);
}

static void keeper(const char *name, int listener, const struct opts *o, struct buf *cmd)
{
	int to[2], from[2], mem[2], memory = -1, big = SES_WINDOW, ctl[2] = { -1, -1 };
	int grant[2] = { -1, -1 };
	struct buf in = { 0 }, out = { 0 };

	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	log_config(o, &logc.none, &logc.max, &logc.files);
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
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, mem))
		fail("socketpair: %s", strerror(errno));
	fcntl(mem[0], F_SETFD, FD_CLOEXEC);
	/* An environment's ports reach the Mac by themselves; a container's
	 * only with -p, as docker's. LINOXS_AUTO_PORTS=0: not at all. */
	const char *want_auto = getenv("LINOXS_AUTO_PORTS");
	if (!o->no_net && !is_container(name) && !(want_auto && !strcmp(want_auto, "0")) &&
	    !socketpair(AF_UNIX, SOCK_STREAM, 0, ctl)) {
		fcntl(ctl[0], F_SETFD, FD_CLOEXEC);
		puts_(cmd, " LINOXS_PORTS=1");
	}
	unlink(file_of(name, "ports-auto"));
	/* folders given while it runs (S_GRANT): only linoxs-vm reads these */
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, grant))
		fail("socketpair: %s", strerror(errno));
	fcntl(grant[0], F_SETFD, FD_CLOEXEC);
	pid_t vm = fork();
	if (vm < 0)
		fail("fork: %s", strerror(errno));
	if (vm == 0) {
		setenv("LINOXS_MEM_TO", xasprintf("%d", mem[1]), 1);
		setenv("LINOXS_GRANT_FD", xasprintf("%d", grant[1]), 1);
		if (ctl[1] >= 0)
			setenv("LINOXS_NET_CTL", xasprintf("%d", ctl[1]), 1);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGINT, SIG_DFL);
		dup2(to[1], 0);
		dup2(from[1], 1);
		boot(cmd, o, 1);
	}
	close(to[1]);
	close(from[1]);
	close(mem[1]);
	close(grant[1]);
	if (ctl[1] >= 0) {
		close(ctl[1]);
		auto_ctl = ctl[0];
		nonblock(auto_ctl);
	}
	nonblock(to[0]);
	nonblock(from[0]);
	nonblock(listener);

	long long began = now_ms(), kill_at = 0;
	unlink(file_of(name, "paused"));	/* the last one was killed */
	health_load(name, o);
	int paused = 0;
	char *paused_file = file_of(name, "paused");
	int ready = 0, keep = 0, programs = 0, used = 0, stopping = 0, gone = 0;
	uint32_t grace = 0;	/* S_SHUTDOWN's arg */
	uint32_t next_id = 1;
	struct pollfd *pf = NULL;

	while (!gone) {
		/* After the last program; or if nobody came. */
		int idle = !programs && !keep && (used || now_ms() - began > 30000);
		if (idle && !stopping)
			stopping = 1;
		if (paused && (stopping || paused > 1)) {	/* to end, it must run */
			paused = 0;
			unlink(paused_file);
			kill(vm, SIGCONT);
			health_resumed();
		}
		if (stopping == 1) {
			/* From here a new `run` waits for the lock and starts
			 * the environment afresh. */
			stopping = 2;
			unlink(file_of(name, "sock"));
			close(listener);
			listener = -1;
			put_frame(&out, 0, S_SHUTDOWN, grace, NULL, 0);
			kill_at = grace == SES_FOREVER ? 0 : now_ms() + 10000 +
				(grace ? grace - 1 : o->systemd ? SES_SYSTEMD_STOP : 5) * 1000LL;
		}
		if (mainp.kill_at && mainp.running && !stopping && now_ms() >= mainp.kill_at) {
			mainp.kill_at = 0;
			put_frame(&out, mainp.id, S_SIGNAL, SIGKILL | SES_ONE, NULL, 0);
		}
		if (!stopping && !paused && health_turn(&out, &next_id))
			programs++;
		if (kill_at && now_ms() > kill_at) {
			fprintf(stderr, "linoxs: the guest did not shut down; killed\n");
			kill(vm, SIGKILL);
			kill_at = 0;
		}

		int np = 3;
		pf = realloc(pf, (size_t)(np + nclients + 2) * sizeof(*pf));	/* the microphone, linoxs-net */
		pf[0] = (struct pollfd){ .fd = from[0], .events = POLLIN };
		pf[1] = (struct pollfd){ .fd = out.len ? to[0] : -1, .events = POLLOUT };
		pf[2] = (struct pollfd){ .fd = listener, .events = POLLIN };
		for (int i = 0; i < nclients; i++) {
			struct client *c = &clients[i];
			short ev = (out.len < 8 * SES_MAX ? POLLIN : 0) | (c->out.len ? POLLOUT : 0);
			pf[np++] = (struct pollfd){ .fd = ev ? c->fd : -1, .events = ev };
		}
		int polled = nclients, micp = np;
		pf[np++] = (struct pollfd){ .fd = out.len < 8 * SES_MAX ? sound_mic_fd() : -1, .events = POLLIN };
		int ctlp = np;
		pf[np++] = (struct pollfd){ .fd = auto_ctl, .events = POLLIN };
		if (poll(pf, (nfds_t)np, (paused ? as_it_is : health_wait)(mainp.kill_at ? (int)(mainp.kill_at > now_ms() ?
				mainp.kill_at - now_ms() < 500 ? mainp.kill_at - now_ms() : 500 : 0) :
			 kill_at || !used ? 500 : -1)) < 0)
			continue;

		/* the microphone, to the guest */
		if (pf[micp].revents) {
			static char mic[16384];
			ssize_t n = read(pf[micp].fd, mic, sizeof(mic));
			if (n > 0)
				put_frame(&out, 0, S_MIC_DATA, 0, mic, (uint32_t)n);
		}

		if (pf[ctlp].revents && auto_ctl >= 0)
			auto_answers(name);

		/* the guest */
		if (pf[0].revents) {
			if (fill(from[0], &in) < 0)
				gone = 1;
			struct ses_frame f;
			size_t at = 0;
			char *p;
			while (get_frame(&in, at, &f, &p) > 0) {
				at += sizeof(f) + f.len;
				if (f.type == S_SOUND) {
					sound_play(f.arg, p, f.len);
					continue;
				}
				if (f.type == S_MIC) {
					sound_mic((int)f.arg);
					continue;
				}
				if (f.type == S_PORT) {
					int port = (int)(f.arg & 0xffff);
					if (auto_ctl >= 0 && !published_tcp(o, port)) {
						char line[16];
						int k = snprintf(line, sizeof(line), "%c%d\n", f.arg >> 16 ? '+' : '-', port);
						(void)!write(auto_ctl, line, (size_t)k);
					}
					continue;
				}
				struct client *c = client_of(f.id);
				if (f.type == S_READY) {
					ready = 1;
					for (int i = 0; i < nclients; i++)
						if (clients[i].fd >= 0 && clients[i].waits_ready)
							put_frame(&clients[i].out, 0, S_READY, 0, NULL, 0);
					continue;
				}
				int is_main = mainp.id && f.id == mainp.id;
				if (f.type == S_EXIT)
					programs--;
				if (is_main && f.type == S_STARTED) {
					mainp.cannot = (int)f.arg;
					if (!f.arg) {
						mainp.st = (struct state){ .started = wall_ms() };
						health_started();
						put_state(name, &mainp.st);
					}
				}
				if (is_main && f.type == S_DATA)
					main_output(name, f.arg, p, f.len);
				if (is_main && f.type == S_EXIT) {
					/* The container ends with it, and with
					 * the VM the client hears of it. */
					mainp.running = 0;
					health_ended();
					mainp.st.status = (int)f.arg;
					mainp.st.finished = wall_ms();
					if (mainp.st.started)
						put_state(name, &mainp.st);
					if (!stopping)
						stopping = 1;
					grace = 1;
					continue;
				}
				health_frame(&f, p);
				if (f.type == S_DATA && f.arg < 3) {
					if (!c || c->quiet) {
						ack(&out, f.id, f.arg, f.len);
						continue;
					}
					c->owed[f.arg] += f.len;
				}
				if (c) {
					put_frame(&c->out, 0, f.type, f.arg, p, f.len);
					if (f.type == S_EXIT || (f.type == S_STARTED && c->quiet && !f.arg))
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
					lost |= o->only_own && !(f.arg & SES_OWN);
					if (c->id || stopping || lost)
						break;
					c->id = next_id++;
					c->quiet = !!(f.arg & SES_QUIET);
					programs++;
					used = 1;
					put_frame(&out, c->id, S_OPEN, f.arg, p, f.len);
					if (c->quiet)
						put_frame(&out, c->id, S_EOF, 0, NULL, 0);
					break;
				case S_MAIN:
					lost |= o->only_own;	/* it comes again */
					if (c->id || stopping || lost)
						break;
					if (mainp.running || !f.len) {
						if (!mainp.running) {
							static const char no[] = "linoxs: it is not running\n";
							put_frame(&c->out, 0, S_FAIL, 0, no, sizeof(no) - 1);
						} else if (f.arg & SES_QUIET) {
							put_frame(&c->out, 0, S_STARTED, 0, NULL, 0);
						} else if (client_of(mainp.id)) {
							static const char no[] = "linoxs: another terminal is attached to it\n";
							put_frame(&c->out, 0, S_FAIL, 0, no, sizeof(no) - 1);
						} else {
							c->id = mainp.id;
							put_frame(&c->out, 0, S_STARTED, 0, NULL, 0);
						}
						break;
					}
					c->id = mainp.id = next_id++;
					c->quiet = !!(f.arg & SES_QUIET);
					mainp.running = used = 1;
					mainp.hold_in = !!(f.arg & SES_HOLD_IN);
					programs++;
					put_frame(&out, c->id, S_OPEN, f.arg | SES_REPORT, p, f.len);
					if (c->quiet && !mainp.hold_in)
						put_frame(&out, c->id, S_EOF, 0, NULL, 0);
					break;
				case S_WAIT:
					c->waits_end = 1;
					break;
				case S_KEEP:
					keep = used = 1;
					c->waits_ready = 1;
					if (ready)
						put_frame(&c->out, 0, S_READY, 0, NULL, 0);
					break;
				case S_STOP: {
					paused *= 2;
					struct ses_stop how = { 0 };
					if (f.len == sizeof(how))
						memcpy(&how, p, sizeof(how));
					if (how.keep)
						mainp.keep = 1;
					if (mainp.running && !stopping) {
						/* ends with its main program */
						if (how.signal > 0 && how.signal <= 64)
							put_frame(&out, mainp.id, S_SIGNAL,
								  (uint32_t)how.signal | SES_ONE, NULL, 0);
						if (f.arg != SES_FOREVER)
							mainp.kill_at = now_ms() + (f.arg ? f.arg - 1 : 10) * 1000LL;
						break;
					}
					if (!stopping) {
						stopping = 1;
						grace = f.arg;
					}
					break;
				}
				case S_PAUSE:
					if (stopping || !ready)
						break;
					if (f.arg && !paused) {
						FILE *pf_ = fopen(paused_file, "w");
						if (pf_) {
							fprintf(pf_, "%d\n", (int)vm);
							fclose(pf_);
						}
						kill(vm, SIGSTOP);
						paused = 1;
					} else if (!f.arg && paused) {
						paused = 0;
						unlink(paused_file);
						kill(vm, SIGCONT);
						health_resumed();
					}
					put_frame(&c->out, 0, S_PAUSE, f.arg, NULL, 0);
					break;
				case S_MEMORY:
					if (memory < 0) {	/* it may only just be starting */
						struct pollfd w = { .fd = mem[0], .events = POLLIN };
						if (poll(&w, 1, 5000) > 0)
							memory = receive_fd(mem[0], MSG_DONTWAIT);
					}
					/* the first thing it hears from us after S_HELLO */
					flush_some(c->fd, &c->out);
					pass_fd(c->fd, memory);
					break;
				case S_GRANT: {
					/* linoxs-vm answers at once: it only notes the path */
					char line[PATH_MAX + 8], got[4] = "";
					int ok = f.len > 4 && f.len < PATH_MAX && !stopping && ready;
					if (ok) {
						snprintf(line, sizeof(line), "+%.*s\n", (int)f.len, (const char *)p);
						struct pollfd w = { .fd = grant[0], .events = POLLIN };
						ok = write(grant[0], line, strlen(line)) == (ssize_t)strlen(line) &&
						     poll(&w, 1, 5000) > 0 && read(grant[0], got, 3) == 3 &&
						     !memcmp(got, "ok\n", 3);
					}
					put_frame(&c->out, 0, S_GRANT, (uint32_t)ok, NULL, 0);
					break;
				}
				case S_INFO: {
					struct ses_info inf = { vm, programs - health_running(), keep };
					put_frame(&c->out, 0, S_INFO, 0, &inf, sizeof(inf));
					break;
				}
				case S_DATA: case S_EOF: case S_WINDOW: case S_SIGNAL: case S_SIZE:
					if (f.type == S_SIGNAL && f.arg == 9)
						paused *= 2;
					if (f.type == S_SIGNAL && mainp.running && (!c->id || c->id == mainp.id)) {
						put_frame(&out, mainp.id, S_SIGNAL, f.arg | SES_ONE, NULL, 0);
						break;
					}
					if (f.type == S_WINDOW && f.arg < 3 && f.len == sizeof(uint32_t)) {
						uint32_t n;
						memcpy(&n, p, sizeof(n));
						c->owed[f.arg] -= n < c->owed[f.arg] ? n : c->owed[f.arg];
					}
					if (f.type == S_EOF && c->id == mainp.id && mainp.hold_in)
						break;
					if (c->id)
						put_frame(&out, c->id, f.type, f.arg, p, f.len);
					break;
				}
			}
			eat(&c->in, at);
			if (g < 0 || lost) {
				if (c->id && c->id == mainp.id) {	/* goes on without it */
					for (uint32_t k = 1; k < 3; k++)
						ack(&out, c->id, k, c->owed[k]);
					if (!mainp.hold_in)
						put_frame(&out, c->id, S_EOF, 0, NULL, 0);
				} else if (c->id && !c->quiet) {	/* its program gets SIGHUP */
					put_frame(&out, c->id, S_CLOSE, 0, NULL, 0);
				}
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
	health_ended();
	if (mainp.id) {
		if (mainp.running) {		/* the VM went first */
			mainp.st.status = 137;
			mainp.st.finished = wall_ms();
		}
		if (mainp.st.started)
			put_state(name, &mainp.st);
	}
	unlink(file_of(name, "ports"));
	unlink(file_of(name, "ports-auto"));
	unlink(paused_file);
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
	if (o->rm && mainp.id && !mainp.keep)
		remove_env(name);
	for (int i = 0; i < nclients; i++) {
		struct client *c = &clients[i];
		if (c->fd < 0)
			continue;
		if (c->waits_end || (c->id && c->id == mainp.id && ready && (stopping || !mainp.running))) {
			if (c->quiet)
				put_frame(&c->out, 0, S_DATA, 2, mainp.first, mainp.nfirst);
			put_frame(&c->out, 0, S_EXIT, (uint32_t)mainp.st.status, NULL, 0);
		} else if (c->id && mainp.id && stopping)	/* killed with the container */
			put_frame(&c->out, 0, S_EXIT, 137, NULL, 0);
		else if (c->id || (c->waits_ready && !ready))
			put_frame(&c->out, 0, S_FAIL, 0, text, strlen(text));
		struct timeval tv = { .tv_sec = 2 };
		fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) & ~O_NONBLOCK);
		setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
		flush_some(c->fd, &c->out);
	}
	/* --restart: a container whose program ended, an environment
	 * whose machine went without being asked to */
	if (ready)
		restart_after(name, is_container(name), mainp.st.status,
			      mainp.st.finished && mainp.st.started ? mainp.st.finished - mainp.st.started : 0,
			      stopping && !(mainp.id && !mainp.running));
	exit(0);
}

/* The kernel command line of an environment's VM. */
static void env_cmdline(struct buf *cmd, const char *name, const struct opts *o, struct locks *locks)
{
	struct list vabs = { 0 }, host = { 0 };

	volumes(&o->vols, &vabs);
	kernel_words(cmd, o->mem ? o->mem : DEFAULT_MEM, o->cpus, o->emulate);
	puts_(cmd, " con=null ssl=null con0=null,null LINOXS_HOSTFD=0,1,2 LINOXS_SESSIONS=1");
	puts_(cmd, o->debug ? " LINOXS_DEBUG=1" : " quiet console=tty1");
	/* d: plain data, not a UML copy-on-write file. Without c, the kernel
	 * takes its own lock on the file too. */
	puts_(cmd, xasprintf(" ubd0d=%s LINOXS_ROOTDEV=/dev/ubda LINOXS_ROOTRW=1",
			     file_of(name, "disk.ext4")));
	net_start_words(name, o, cmd);		/* user-defined networks */
	char *id = read_line(file_of(name, "id"));	/* a container's host name, in docker */
	add(&host, o->hostname ? o->hostname : id ? xasprintf("%.12s", id) : name);
	put_list(cmd, "LINOXS_NAME", &host);
	if (o->systemd)
		puts_(cmd, " LINOXS_INIT=systemd");
	if (o->mac_files > 0 && !is_container(name)) {
		/* the home folder at its own path, and /Volumes (decision 0024) */
		struct list h = { 0 };
		add(&h, mac_home());
		put_list(cmd, "LINOXS_MAC", &h);
	}
	attach_volumes(&vabs, cmd, locks);
	put_list(cmd, "LINOXS_VOL", &vabs);
	struct list hosts = { 0 };
	for (int i = 0; i < o->hosts.n; i++)
		add(&hosts, o->hosts.v[i]);
	net_links(o, &hosts);		/* --link */
	put_list(cmd, "LINOXS_HOSTS", &hosts);
	if (o->mac_address)
		puts_(cmd, xasprintf(" LINOXS_HWADDR=%s", o->mac_address));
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
		hold_signals(0);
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
		ports_file = file_of(name, "ports");
		keeper(name, listener, o, &cmd);
	}
	close(listener);
	close(lock_fd);
	for (int i = 0; i < vol.n; i++)
		close(vol.fd[i]);
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

void hold_signals(int on)
{
	sigset_t s;

	sigemptyset(&s);
	sigaddset(&s, SIGINT);
	sigaddset(&s, SIGTERM);
	sigaddset(&s, SIGHUP);
	sigaddset(&s, SIGQUIT);
	sigprocmask(on ? SIG_BLOCK : SIG_UNBLOCK, &s, NULL);
}

int served(const char *name)
{
	struct ses_frame f;
	int s = sock(name, 0);

	if (s < 0)
		return -1;
	/* It may be closing down: then it never says hello. */
	if (recv(s, &f, sizeof(f), MSG_WAITALL) == sizeof(f) && f.type == S_HELLO)
		return s;
	close(s);
	return -1;
}

/* A served connection to NAME's keeper, starting one with O if there is
 * none (O NULL: return -1 then). *STARTED says which it was. */
int reach(const char *name, const struct opts *o, int *started)
{
	/* Its keeper may be shutting down: that takes up to SES_SYSTEMD_STOP
	 * with systemd, then the disk */
	long long until = now_ms() + (SES_SYSTEMD_STOP + 15) * 1000LL;

	*started = 0;
	while (1) {
		int s = served(name);
		if (s >= 0)
			return s;
		if (!env_exists(name)) {	/* --rm: it has just gone */
			if (!o)
				return -1;
			fail("no such container: %s", name);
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

void send_all(int s, struct buf *b)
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

/* docker's keys to leave a main program and its terminal running */
const char *detach_with = "ctrl-p,ctrl-q";

/* One of them: 'a', or "ctrl-" and a letter or one of @[\\]^_ ; -1: no key */
static int key_of(const char *k, size_t n)
{
	if (n == 1)
		return (unsigned char)*k;
	if (n == 3 && !strncasecmp(k, "del", 3))
		return 127;
	if (n != 6 || strncasecmp(k, "ctrl-", 5))
		return -1;
	return isalpha((unsigned char)k[5]) ? k[5] & 0x1f : strchr("@[\\]^_", k[5]) ? k[5] - 64 : -1;
}

void check_detach_keys(const char *keys)
{
	for (const char *k = keys; *k; k += strcspn(k, ",") + !!k[strcspn(k, ",")])
		if (key_of(k, strcspn(k, ",")) < 0 && (fail_status = 1))
			fail("--detach-keys %s: want keys like a or ctrl-a, with commas between them", keys);
}

/*
 * Takes these keys out of the N bytes at B; their beginning at the end waits for
 * the next key. Returns how many bytes are for the program; *LEAVE: go after them.
 */
static ssize_t detach_keys(char **b, ssize_t n, int *leave)
{
	static int keys[32], nkeys = -1, held;
	ssize_t k = 0;

	if (nkeys < 0) {
		nkeys = 0;
		for (const char *p = detach_with; *p && nkeys < 32; p += strcspn(p, ",") + !!p[strcspn(p, ",")])
			keys[nkeys++] = key_of(p, strcspn(p, ","));
	}
	char *out = malloc((size_t)n + 32);
	if (!out)
		fail("out of memory");
	for (ssize_t i = 0; i < n; i++) {
		int c = (unsigned char)(*b)[i];

		while (held && c != keys[held]) {	/* not them: the program's, but for */
			int keep = held - 1;		/* what may be their beginning again */
			while (keep && memcmp(keys, keys + held - keep, (size_t)keep * sizeof(*keys)))
				keep--;
			for (int j = 0; j < held - keep; j++)
				out[k++] = (char)keys[j];
			held = keep;
		}
		if (held < nkeys && c == keys[held]) {
			if (++held == nkeys) {
				held = 0;
				*leave = 1;
				break;
			}
		} else {
			out[k++] = (char)c;
		}
	}
	*b = out;
	return k;
}

/*
 * A link from a program in Linux, for the Mac's browser or mail program. As
 * window/notify.m's open_link: nothing that starts another program or opens a
 * file, and no more than 5 in 10 seconds, whatever Linux sends.
 */
static void open_link(const char *p, size_t len)
{
	static const char *const kinds[] = { "http://", "https://", "mailto:" };
	static long long times[5];
	static int at;
	const char *with = getenv("LINOXS_OPEN");	/* for tests */
	char url[4097];
	int ok = 0;

	if (!len || len >= sizeof(url))
		return;
	for (size_t i = 0; i < len; i++)
		if ((unsigned char)p[i] <= ' ' || p[i] == 127)
			return;
	memcpy(url, p, len);
	url[len] = 0;
	for (size_t i = 0; i < sizeof(kinds) / sizeof(*kinds); i++)
		ok |= !strncasecmp(url, kinds[i], strlen(kinds[i]));
	/* No link: the browser itself (open-on-mac with nothing to open) */
	int browser = !strcmp(url, "about:browser");
	char app[PATH_MAX];
	if (browser)
		ok = !with && !default_browser(app, sizeof(app));
	if (!ok || (times[at] && now_ms() - times[at] < 10000))
		return;
	times[at] = now_ms();
	at = (at + 1) % 5;

	pid_t pid = fork(), w;
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR);
		for (int i = 0; i < 3; i++)
			dup2(null, i);
		if (fork())		/* nobody waits for it */
			_exit(0);
		if (with)
			execl(with, with, url, (char *)NULL);
		else if (browser)
			execl("/usr/bin/open", "open", app, (char *)NULL);
		else
			execl("/usr/bin/open", "open", "-u", url, (char *)NULL);
		_exit(127);
	}
	while (pid > 0 && (w = waitpid(pid, NULL, 0)) < 0 && errno == EINTR)
		;
}

/*
 * Run one program (TYPE S_OPEN) or a container's main one (S_MAIN), with
 * REQUEST from build_request, and return its exit status. FLAGS: SES_*.
 * INPUT: our stdin is for it. -1: it was not started, as the environment was
 * just stopping.
 */
int attach_mask;	/* --attach: which of stdin, out and err (bits 1, 2, 4); 0: all */

int attend(int s, const struct buf *request, uint32_t type, uint32_t flags, int input)
{
	int shown = attach_mask ? attach_mask : 7;
	if (!(shown & 1))
		input = 0;
	int tty = !!(flags & SES_TTY), in_open = input, status = -1, begun = 0, leave = 0;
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
	hold_signals(0);	/* they reach the program from here on */
	put_frame(&out, 0, type, flags, request->s, request->len);
	if (!input)
		put_frame(&out, 0, S_EOF, 0, NULL, 0);
	if (tty) {
		put_size(&out);
		sigaction(SIGWINCH, &sa, NULL);
		if (input && !tcgetattr(0, &saved_tio)) {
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
			{ .fd = in_open && credit > 32 ? 0 : -1, .events = POLLIN },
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
			static char raw[SES_CHUNK];
			char *b = raw;
			/* detach_keys may give back up to 32 that it held */
			ssize_t n = read(0, b, credit - 32 < sizeof(raw) - 32 ? credit - 32 : sizeof(raw) - 32);
			int got = n > 0;
			if (got && tty && type == S_MAIN)
				n = detach_keys(&b, n, &leave);
			if (n > 0) {
				credit -= (uint32_t)n;
				put_frame(&out, 0, S_DATA, 0, b, (size_t)n);
			}
			if (b != raw)
				free(b);
			if (leave) {
				send_all(s, &out);
				restore_tty();
				fprintf(stderr, "\nlinoxs: left it running\n");
				return 0;
			}
			if (got) {
				;	/* also if it was only a ^P, so far */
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
				begun |= f.type != S_HELLO;
				if (f.type == S_DATA && (f.arg == 1 || f.arg == 2)) {
					if (tty)
						osc52_scan(p, f.len);	/* copying, in the Mac's Terminal */
					if (shown & (1 << f.arg))
						write_out((int)f.arg, p, f.len);
					put_frame(&out, 0, S_WINDOW, f.arg, &n, sizeof(n));
				} else if (f.type == S_LINK && (flags & SES_LINKS)) {
					open_link(p, f.len);
				} else if (f.type == S_WINDOW && f.len == sizeof(n)) {
					memcpy(&n, p, sizeof(n));
					credit += n;
				} else if (f.type == S_EXIT) {
					status = (int)f.arg;
					if (f.len == sizeof(programs_stamp))
						memcpy(&programs_stamp, p, f.len);
				} else if (f.type == S_FAIL) {
					restore_tty();
					fwrite(p, 1, f.len, stderr);
					status = 125;
				}
			}
			eat(&in, at);
			if (end && status < 0 && !begun && type == S_MAIN) {
				restore_tty();
				for (size_t i = 0; i < sizeof(sigs) / sizeof(*sigs); i++)
					signal(sigs[i], SIG_DFL);
				return -1;
			}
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
void saved_options(const char *name, struct opts *o)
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
int nearly_full(char **left)
{
	struct statfs st;

	if (statfs(home(), &st) || (long long)st.f_bavail * st.f_bsize >= 256LL << 20)
		return 0;
	*left = strdup(size_text((long long)st.f_bavail * st.f_bsize));
	return 1;
}

static void warn_if_full(void)
{
	char *left;

	if (nearly_full(&left))
		fprintf(stderr, "linoxs: the Mac's disk is full (%s left): programs may get I/O errors or a "
			"read-only disk. Make room, then stop it and start it again.\n",
			left);
}

/* The ordinary user, NAME:UID: called as on the Mac, and with the same number,
 * so that files in shared folders are theirs on both sides. NULL for root. */
char *person_here(void)
{
	struct passwd *pw = getuid() ? getpwuid(getuid()) : NULL;
	char name[33];
	size_t n = 0;

	for (const char *p = pw ? pw->pw_name : ""; *p && n < sizeof(name) - 1; p++) {
		char c = (char)tolower((unsigned char)*p);
		if ((c >= 'a' && c <= 'z') || c == '_' || (n && ((c >= '0' && c <= '9') || c == '-')))
			name[n++] = c;
	}
	name[n] = 0;
	return pw ? xasprintf("%s:%u", n ? name : "me", (unsigned)getuid()) : NULL;
}

/* What S_OPEN and S_MAIN carry: the program (ARGV, or the environment's own
 * if there is none), its variables, user and directory. */
void build_request(const char *name, const struct opts *o, int tty, int argc, char **argv, struct buf *req)
{
	struct list ep = { 0 }, cmd = { 0 }, args = { 0 }, envv = { 0 };

	/* Only as docker start: with no PROGRAM, the image's own. With one,
	 * it runs by itself, as docker exec does. */
	if (o->entrypoint) {
		if (*o->entrypoint)
			add(&args, o->entrypoint);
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
	if (is_paused(name))
		fail("%s is paused: linoxs unpause %s first", name, name);

	env_set(&envv, "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "");
	if (tty)
		env_set(&envv, xasprintf("TERM=%s", getenv("TERM") && isatty(1) ? getenv("TERM") : "xterm"), "");
	else if (getenv("TERM") && isatty(1))
		env_set(&envv, xasprintf("TERM=%s", getenv("TERM")), "");
	if (!access(file_of(name, "env"), F_OK))
		env_file(&envv, file_of(name, "env"));
	for (int i = 0; i < o->env_files.n; i++)
		env_file(&envv, o->env_files.v[i]);
	for (int i = 0; i < o->env.n; i++)
		env_set(&envv, o->env.v[i], "--env");

	const char *user = o->user ? o->user : read_line(file_of(name, "user"));
	const char *dir = o->workdir ? o->workdir : read_line(file_of(name, "workdir"));
	const char *person = read_line(file_of(name, "person"));
	/* an image that says nothing: in an environment, the user's home */
	if ((!dir || !*dir) && is_container(name))
		dir = "/";
	if (!person && o->desktop && !is_container(name)) {
		/* An environment made before it had one (decision 0008): its
		 * windows are the Mac user's from now on, as a new one's are */
		person = person_here();
		FILE *f = person ? fopen(file_of(name, "person"), "wx") : NULL;
		if (f && (fprintf(f, "%s\n", person) < 0 || fclose(f)))
			unlink(file_of(name, "person"));
	}
	if (!person && o->with_person)
		person = person_here();
	if (person) {
		char *who = strndup(person, strcspn(person, ":"));
		/* Windows (gui, desktops, apps from the Dock) are the Mac user's,
		 * whatever user the image names; only -u says otherwise. run and
		 * shell keep the image's (the owner, 21 Dec 2026). */
		if (o->desktop && !o->user) {
			user = who;
			if (dir && !o->workdir && !strcmp(dir, "/"))	/* an image that says nothing */
				dir = "";		/* their home */
		}
		if (o->with_person || (user && !strcmp(user, who)))
			field(req, 'P', person);
	}
	for (int i = 0; i < args.n; i++)
		field(req, 'A', args.v[i]);
	for (int i = 0; i < envv.n; i++)
		field(req, 'E', envv.v[i]);
	field(req, 'U', user ? user : "");
	field(req, 'W', dir ? dir : "");
	if (req->len > SES_MAX)
		fail("arguments and environment too long (%zu bytes, max %d)", req->len, SES_MAX);
}

int env_run(const char *name, const struct opts *given, int nopts, char **optv,
	    int argc, char **argv)
{
	struct opts o = { 0 };
	struct buf req = { 0 };
	int started, tty = isatty(0) && isatty(1) && (!given->attach || (given->attach & 1));

	need(name);
	attach_mask = given->attach;
	if (given->rm)
		fail("--rm is for images; an environment is removed with linoxs env rm %s", name);
	saved_options(name, &o);
	parse(&o, nopts, optv);		/* run's own come after, and win */
	if (given->cpu_quota || given->cpu_period)
		o.cpus = given->cpus;
	settle_options(&o);
	build_request(name, &o, tty, argc, argv, &req);

	int s = reach(name, &o, &started);
	if (!started && (given->vols.n || given->systemd || given->ports.n || given->mem || given->no_net || given->set.n ||
			 given->mac_files))
		fail("%s is already running: -v, -p, -m, --no-net, --mac-files and settings apply only when it "
		     "starts (linoxs %sstop %s first)", name, is_container(name) ? "" : "env ", name);
	uint32_t flags = tty ? SES_TTY | (isatty(2) ? SES_TTY_ERR : 0) : 0;
	if (!is_container(name))	/* those have docker's environment, no more */
		flags |= SES_LINKS | gpu_flag();
	int status = attend(s, &req, S_OPEN, flags, 1);
	warn_if_full();
	apps_follow(name);
	return status;
}

/* linoxs gui [OPTIONS] NAME [PROGRAM [ARGS...]]: PROGRAM's windows on the Mac
 * (decision 0013). linoxs-window gets the session's stdin and stdout, over
 * which the program's Wayland connections come, and the machine's memory,
 * where its pictures are. */
/* SES_GPU, if there is what programs need to draw with the Mac's GPU */
uint32_t gpu_flag(void)
{
	char *own = xasprintf("%s/linoxs-gpu", exe_dir());
	const char *driver = getenv("LINOXS_GPU_DRIVER");
	int have = !access(own, X_OK) && !access(driver ? driver : GPU_DRIVER, R_OK);

	free(own);
	return have ? SES_GPU : 0;
}

static struct list with_first(const struct list *l, const char *word)
{
	struct list r = { 0 };

	add(&r, word);
	for (int i = 0; i < l->n; i++)
		add(&r, l->v[i]);
	return r;
}

int env_gui(int argc, char **argv)
{
	struct opts given = { 0 }, o = { 0 };
	struct buf req = { 0 }, ask = { 0 };
	int started, to[2], from[2], n = parse(&given, argc, argv);
	const char *theirs = getenv("LINOXS_GUI_FDS");	/* window/app.m started us */
	pid_t pid = 0;

	if (n >= argc)
		fail("usage: linoxs gui [OPTIONS] NAME PROGRAM [ARGS...]");
	const char *name = argv[n];
	need(name);
	saved_options(name, &o);
	parse(&o, n, argv);
	/* Java asks nobody how large things are to be. linoxs-window has noted
	 * the last screen's scale. */
	const char *scale = read_line(xasprintf("%s/scale", home()));
	setenv("LINOXS_HOME", home(), 1);
	char *java = xasprintf("J2D_UISCALE=%d", scale && atoi(scale) > 0 ? atoi(scale) : 2);
	o.env = with_first(&o.env, java);
	o.desktop = 1;
	if (argc > n + 1 && !strcmp(argv[n + 1], "/usr/local/bin/linoxs-desktop"))
		desktop_refresh(name);
	build_request(name, &o, 0, argc - n - 1, argv + n + 1, &req);
	int s = reach(name, &o, &started);

	/* Its answer is the first that comes: served() has read S_HELLO */
	put_frame(&ask, 0, S_MEMORY, 0, NULL, 0);
	send_all(s, &ask);
	struct pollfd w = { .fd = s, .events = POLLIN };
	int mem = poll(&w, 1, 8000) > 0 ? receive_fd(s, 0) : -1;
	if (mem < 0)	/* an older keeper does not know the question */
		fail("%s was started by an older linoxs: stop it, then try again", name);
	if (theirs) {
		int at;
		unsetenv("LINOXS_GUI_FDS");
		if (sscanf(theirs, "%d %d %d", &from[1], &to[0], &at) != 3)
			fail("LINOXS_GUI_FDS: %s", theirs);
		pass_fd(at, mem);
		close(at);
		from[0] = to[1] = -1;
	} else if (pipe(to) || pipe(from)) {
		fail("pipe: %s", strerror(errno));
	}
	const char *prog = argc > n + 1 ? argv[n + 1] : name, *base = strrchr(prog, '/');
	if (!theirs)
		pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0 && !theirs) {
		char *exe = xasprintf("%s/linoxs-window", exe_dir());
		char **a = calloc((size_t)n + 8, sizeof(*a));	/* for app.m: to do it again */
		if (!a)
			_exit(125);
		a[0] = exe;
		a[1] = xasprintf("%s", base ? base + 1 : prog);
		a[2] = xasprintf("%d", from[0]);
		a[3] = xasprintf("%d", to[1]);
		a[4] = xasprintf("%d", mem);
		a[5] = absolute(dir_of(name));
		a[6] = xasprintf("%s/linoxs", exe_dir());
		memcpy(a + 7, argv, (size_t)n * sizeof(*a));
		close(s);
		close(to[0]);
		close(from[1]);
		fcntl(mem, F_SETFD, 0);
		hold_signals(0);
		execv(exe, a);
		fprintf(stderr, "linoxs: %s: %s\n", exe, strerror(errno));
		_exit(125);
	}
	close(to[1]);
	close(from[0]);
	close(mem);
	/* attend() is between our descriptors 0 and 1 and the program */
	dup2(to[0], 0);
	dup2(from[1], 1);
	close(to[0]);
	close(from[1]);
	signal(SIGPIPE, SIG_IGN);
	int status = attend(s, &req, S_OPEN, SES_WINDOWS | gpu_flag(), 1), st;
	close(0);
	close(1);
	if (pid)
		waitpid(pid, &st, 0);
	warn_if_full();
	apps_follow(name);
	return status;
}

/* NAME, with options before or after it. */
static void copy_file(const char *from, const char *to)
{
	if (clonefile(from, to, 0) && errno != ENOENT)
		fail("%s: %s", to, strerror(errno));
}

/* What belongs to an environment that does not run. The image's name is last
 * in a backup: with it, all of it is there. */
const char *const env_files[] = { "disk.ext4", "env", "workdir", "user", "entrypoint",
	"cmd", "options", "person", "id", "stopsignal", "image", NULL };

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

/* Out of sight first, so that no run can find half of it. */
void remove_env(const char *name)
{
	static int n;
	char *old = xasprintf("%s/envs/.old-%d-%d", home(), (int)getpid(), n++);

	if (rename(dir_of(name), old))
		fail("%s: %s", name, strerror(errno));
	net_forget(name);
	apps_removed(old);
	remove_dir(old);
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

/* A container made with --rm whose keeper was killed? */
static void sweep_one(const char *name)
{
	struct opts o = { 0 };
	struct state st = get_state(name);

	/* Or killed just before it removed it; not one between the two halves
	 * of a restart. */
	if (!st.started || (st.finished && wall_ms() - st.finished < 60000) || is_up(name))
		return;
	saved_options(name, &o);
	int l = o.rm ? lock(name, 0) : -1;
	if (l >= 0) {
		st = get_state(name);
		if (st.started && (!st.finished || wall_ms() - st.finished >= 60000))
			remove_env(name);
		close(l);
	}
}

/* Remove what commands that were killed have left: .new-PID, .old-PID-N. */
void sweep(void)
{
	struct dirent *e;
	DIR *d = opendir(xasprintf("%s/envs", home()));

	while (d && (e = readdir(d))) {
		int pid = 0;

		if ((sscanf(e->d_name, ".new-%d", &pid) == 1 || sscanf(e->d_name, ".old-%d", &pid) == 1) &&
		    pid > 0 && kill(pid, 0) && errno == ESRCH)
			remove_dir(dir_of(e->d_name));
		else if (env_exists(e->d_name) && is_container(e->d_name))
			sweep_one(e->d_name);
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
	char *id = xasprintf("%s/id", tmp);

	if (!access(id, F_OK)) {	/* a container; a copy needs an id of its own */
		unsigned char b[32];
		FILE *f;

		arc4random_buf(b, sizeof(b));
		unlink(id);
		f = fopen(id, "w");
		for (size_t i = 0; f && i < sizeof(b); i++)
			fprintf(f, "%02x", b[i]);
		if (!f || fprintf(f, "\n%lld\n", wall_ms()) < 0 || fclose(f))
			fail("%s: %s", id, strerror(errno));
	}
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
		fail("%s is running (linoxs %sstop %s first)", name, is_container(name) ? "" : "env ", name);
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

static volatile sig_atomic_t interrupted;

static void on_interrupt(int sig)
{
	interrupted = sig;
}

/* PROGRAM (NULL-terminated) of the unpack root, with DISK as its /dev/ubda, in
 * a VM of its own. What it says goes to SAID, or if that is NULL to stderr.
 * Returns its exit status. */
static int disk_program(const char *disk, const char *const *program, struct buf *said)
{
	char *self = xasprintf("%s/linoxs", exe_dir()), b[4096];
	const char *av[24] = { self, "run", "--no-net", "--no-cwd", "--root",
		xasprintf("%s/../guest/unpack-root", exe_dir()), "--disk", disk };
	int p[2], ac = 8;
	ssize_t n;

	while (*program && ac < 23)
		av[ac++] = *program++;
	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);
		dup2(null, 0);
		/* Not our terminal: its console would set it up, and lose what
		 * has been typed for the program that comes after this. */
		dup2(p[1], 1);
		dup2(p[1], 2);
		close(p[0]);
		close(p[1]);
		execv(self, (char *const *)av);
		_exit(125);
	}
	int status;
	/* ^C ends the child, or comes too late to: either way we clean up */
	void (*old)(int) = signal(SIGINT, on_interrupt);
	close(p[1]);
	while ((n = read(p[0], b, sizeof(b))) > 0 || (n < 0 && errno == EINTR))
		if (n > 0) {
			if (said)
				put(said, b, (size_t)n);
			else
				(void)!write(2, b, (size_t)n);
		}
	close(p[0]);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	signal(SIGINT, old);
	if (interrupted)
		exit(130);
	return WIFEXITED(status) ? WEXITSTATUS(status) : 125;
}

void prepare_disk(const char *mode, const char *disk)
{
	if (disk_program(disk, (const char *const[]){ "linoxs-unpack", mode, "/dev/ubda", NULL }, NULL))
		fail("preparing the disk failed");
}

static char *growing;

static void not_grown(void)
{
	if (growing)
		unlink(growing);
}

/* A larger DISK for WHAT, whose lock the caller has. All is done to a clone,
 * which takes the disk's place at the end: until then, whatever happens, the
 * disk is as it was. */
void grow_disk(const char *disk, const char *what, const char *size)
{
	int fd, st;
	char *left;
	struct stat was;
	struct buf said = { 0 };
	static int once;

	if (stat(disk, &was))
		fail("%s: %s", disk, strerror(errno));
	long long want = size_option(size, 0);
	if (want < was.st_size)
		fail("%s: its disk is %s, and can only grow", what, size_text(was.st_size));
	if (nearly_full(&left))
		fail("%s: %s (%s left)", home(), strerror(ENOSPC), left);
	char *next = xasprintf("%s.larger", disk);
	unlink(next);			/* of one that was killed */
	if (!once++)
		atexit(not_grown);
	growing = next;
	if (clonefile(disk, next, 0) || truncate(next, (off_t)want))
		fail("%s: %s", next, strerror(errno));
	/* First what a killed VM left in the journal; 1: put right */
	st = disk_program(next, (const char *const[]){ "e2fsck", "-f", "-p", "/dev/ubda", NULL }, &said);
	if (st <= 1)
		st = disk_program(next, (const char *const[]){ "resize2fs", "/dev/ubda", NULL }, &said);
	if (st) {
		(void)!write(2, said.s, said.len);
		fail("%s: its disk could not be made larger; it is as it was", what);
	}
	fd = open(next, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || fcntl(fd, F_FULLFSYNC) || rename(next, disk))
		fail("%s: %s; it is as it was", next, strerror(errno));
	growing = NULL;
	close(fd);
}

/* update --size: for NAME, which must be stopped */
void env_grow(const char *name, const char *size)
{
	int l = env_lock(name);

	grow_disk(xasprintf("%s", file_of(name, "disk.ext4")), name, size);
	close(l);
}

static void save(FILE *f, const char *opt, const char *v)
{
	if (strchr(v, '\n'))
		fail("%s: a line break cannot be saved", opt);
	fprintf(f, "%s\n%s\n", opt, v);
}

static void write_args(const char *path, const struct list *l)
{
	unlink(path);		/* it may be a clone of the image's */
	FILE *f = l->n ? fopen(path, "w") : NULL;

	for (int i = 0; f && i < l->n; i++)
		fwrite(l->v[i], 1, strlen(l->v[i]) + 1, f);
	if (l->n && (!f || fclose(f)))
		fail("%s: %s", path, strerror(errno));
}

/* Make an environment, or a CONTAINER. ENTRYPOINT, CMD: instead of the
 * image's, or NULL. */
/* --volumes-from NAME[:ro]: what that has, as docker but for tmpfs, in places
 * where nothing of one's own goes */
static void volumes_from(struct opts *o)
{
	struct list all = { 0 };

	for (int i = 0; i < o->vols_from.n; i++) {
		const char *w = o->vols_from.v[i], *c = strchr(w, ':');
		const char *given = c ? strndup(w, (size_t)(c - w)) : w, *from = find_any(given);
		if (!from)
			fail("--volumes-from: no such container: %s", given);
		struct opts x = { 0 };

		if (c && strcmp(c, ":ro") && strcmp(c, ":rw") && strcmp(c, ":z") && strcmp(c, ":Z"))
			fail("--volumes-from %s: want NAME, NAME:ro or NAME:rw", w);
		saved_options(from, &x);
		for (int k = 0; k < x.vols.n; k++) {
			const char *v = x.vols.v[k], *at = strchr(v, ':') + 1;
			size_t n = strcspn(at, ":");
			int own = !strncmp(v, "tmpfs:", 6);

			for (int j = 0; j < o->vols.n; j++) {
				const char *g = strchr(o->vols.v[j], ':');
				g = g ? g + 1 : o->vols.v[j];
				own |= strcspn(g, ":") == n && !strncmp(g, at, n);
			}
			if (!own)
				add(&all, c && !strcmp(c, ":ro") ? xasprintf("%s%sro", v, at[n] ? "," : ":") : v);
		}
	}
	for (int i = 0; i < o->vols.n; i++)
		add(&all, o->vols.v[i]);
	o->vols = all;
}

static void add_label(struct list *l, const char *v)	/* the last of a name counts */
{
	size_t n = strcspn(v, "=");

	for (int i = 0; i < l->n; i++)
		if (strcspn(l->v[i], "=") == n && !strncmp(l->v[i], v, n)) {
			l->v[i] = v;
			return;
		}
	add(l, v);
}

/* --label-file: a label on each line */
static void read_labels(struct opts *o)
{
	struct list all = { 0 };

	for (int i = 0; i < o->label_files.n; i++) {
		char *text = read_file(o->label_files.v[i]), *l;

		if (!text)
			fail("--label-file %s: %s", o->label_files.v[i], strerror(errno));
		while ((l = strsep(&text, "\n"))) {
			l += strspn(l, " \t");
			l[strcspn(l, "\r")] = 0;
			if (*l == '=')
				fail("--label-file %s: a line without a name: %s", o->label_files.v[i], l);
			if (*l && *l != '#' && !strchr(l, '='))		/* as in an --env-file */
				l = getenv(l) ? xasprintf("%s=%s", l, getenv(l)) : "";
			if (*l && *l != '#')
				add_label(&all, l);
		}
	}
	for (int i = 0; i < o->labels.n; i++)
		add_label(&all, o->labels.v[i]);
	o->labels = all;
}

/* What docker's options say by way of others: before they are used */
void settle_options(struct opts *o)
{
	if (o->cpu_quota || o->cpu_period) {
		if (o->cpus)
			fail("--cpus and --cpu-quota or --cpu-period say the same: give one of them");
		o->cpus = cpus_of(o->cpu_quota, o->cpu_period);
		o->cpu_quota = o->cpu_period = NULL;
	}
	cpu_count(o->cpus);		/* or fail */
	if (o->rm && restart_policy(o->restart, NULL) != RESTART_NO)
		fail("Conflicting options: --restart and --rm");
	read_labels(o);
	volumes_from(o);
	o->label_files.n = o->vols_from.n = 0;
}

void env_make(const char *name, struct opts *o, int container, const struct list *entrypoint,
	      const struct list *cmd)
{
	/* Check everything before the long part. */
	struct list vabs = { 0 }, envv = { 0 };
	net_check(o);
	settle_options(o);
	volumes(&o->vols, &vabs);
	for (int i = 0; i < o->env_files.n; i++)
		env_file(&envv, o->env_files.v[i]);
	for (int i = 0; i < o->env.n; i++)
		env_set(&envv, o->env.v[i], "--env");
	char *img = image_dir(o->image, o->platform);
	image_platform(o, img);

	char *tmp = env_new_dir();
	static const char *const conf[] = { "env", "workdir", "user", "entrypoint", "cmd" };
	for (size_t i = 0; i < sizeof(conf) / sizeof(*conf); i++)
		copy_file(xasprintf("%s/%s", img, conf[i]), xasprintf("%s/%s", tmp, conf[i]));

	if (container) {
		ports_of_image(o, img);
		health_make(tmp, strrchr(img, '/') ? strrchr(img, '/') + 1 : img, o);
		copy_file(xasprintf("%s/stopsignal", img), xasprintf("%s/stopsignal", tmp));
		if (entrypoint)
			write_args(xasprintf("%s/entrypoint", tmp), entrypoint);
		if (cmd)
			write_args(xasprintf("%s/cmd", tmp), cmd);
		FILE *id = fopen(xasprintf("%s/id", tmp), "w");	/* env_named fills it in */
		if (id)
			fclose(id);
	}

	FILE *f = fopen(xasprintf("%s/image", tmp), "w");
	/* its name, and what that was then: inspect shows both */
	if (!f || fprintf(f, "%s\n%s\n", o->image, strrchr(img, '/') ? strrchr(img, '/') + 1 : img) < 0 || fclose(f))
		fail("%s: %s", tmp, strerror(errno));
	f = fopen(xasprintf("%s/options", tmp), "w");
	if (!f)
		fail("%s: %s", tmp, strerror(errno));
	for (int i = 0; i < vabs.n; i++) {
		if (is_named(vabs.v[i]))
			volume_make(strndup(vabs.v[i], strcspn(vabs.v[i], ":")), NULL);
		save(f, "-v", vabs.v[i]);
	}
	for (int i = 0; i < o->ports.n; i++)
		save(f, "-p", o->ports.v[i]);
	for (int i = 0; i < envv.n; i++)
		save(f, "-e", envv.v[i]);
	for (int i = 0; i < o->hosts.n; i++)
		save(f, "--add-host", o->hosts.v[i]);
	for (int i = 0; i < o->labels.n; i++)
		save(f, "--label", o->labels.v[i]);
	for (int i = 0; i < o->expose.n; i++)
		save(f, "--expose", o->expose.v[i]);
	if (o->hostname)
		save(f, "--hostname", o->hostname);
	if (o->user)
		save(f, "-u", o->user);
	if (o->workdir)
		save(f, "-w", o->workdir);
	if (o->entrypoint && !container)
		save(f, "--entrypoint", o->entrypoint);
	if (o->mem)
		save(f, "-m", o->mem);
	if (o->cpus)
		save(f, "--cpus", o->cpus);
	if (o->no_net)
		fputs("--no-net\n", f);
	if (o->rm)
		fputs("--rm\n", f);
	if (o->systemd)
		fputs("--init=systemd\n", f);
	if (o->mac_files)
		fputs(o->mac_files > 0 ? "--mac-files\n" : "--no-mac-files\n", f);
	if (o->emulate)
		save(f, "--emulate", o->emulate);
	if (o->interactive)
		fputs("-i\n", f);
	if (o->tty)
		fputs("-t\n", f);
	if (o->stop_signal)
		save(f, "--stop-signal", o->stop_signal);
	if (o->stop_timeout)
		save(f, "--stop-timeout", o->stop_timeout);
	if (o->restart && restart_policy(o->restart, NULL) != RESTART_NO)
		save(f, "--restart", o->restart);
	for (int i = 0; i < o->networks.n; i++)
		save(f, "--network", o->networks.v[i]);
	for (int i = 0; i < o->links.n; i++)
		save(f, "--link", o->links.v[i]);
	if (o->mac_address)
		save(f, "--mac-address", o->mac_address);
	if (o->log_driver)
		save(f, "--log-driver", o->log_driver);
	for (int i = 0; i < o->log_opts.n; i++)
		save(f, "--log-opt", o->log_opts.v[i]);
	for (int i = 0; i < o->set.n; i++) {
		char *opt = xasprintf("--%s", o->set.v[i]), *v = strchr(opt, '=');

		*v++ = 0;
		if (!strcmp(opt, "--read-only"))
			fputs("--read-only\n", f);
		else
			save(f, opt, !strcmp(v, "max") ? "-1" : v);
	}
	if (fclose(f))
		fail("%s: %s", tmp, strerror(errno));
	char *person = container ? NULL : person_here();
	if (person && (!(f = fopen(xasprintf("%s/person", tmp), "w")) || fprintf(f, "%s\n", person) < 0 || fclose(f)))
		fail("%s: %s", tmp, strerror(errno));

	/*
	 * The disk: a clone of the image's, which shares its blocks with it on
	 * the Mac until either changes. A guest then gives it what an image
	 * does not need: a journal, so that a killed VM leaves it consistent,
	 * and room (linoxs-unpack --writable). That takes a VM, so the first
	 * disk of an image is kept for those that follow (ready.c).
	 */
	char *left;
	if (nearly_full(&left))		/* as env_copy */
		fail("%s: %s (%s left)", home(), strerror(ENOSPC), left);
	char *disk = xasprintf("%s/disk.ext4", tmp);
	struct stat st;
	int is_ready = !o->size && ready_clone(img, disk);
	if ((!is_ready && clonefile(xasprintf("%s/rootfs.ext4", img), disk, 0)) || chmod(disk, 0600) || stat(disk, &st))
		fail("%s: %s", disk, strerror(errno));
	if (o->size) {
		if (truncate(disk, (off_t)size_option(o->size, (long long)st.st_size)))
			fail("%s: %s", disk, strerror(errno));
	}
	if (!is_ready)
		prepare_disk("--writable", disk);
	if (!is_ready && !o->size)
		ready_keep(img, disk);
	if (!o->size)
		ready_own(img, disk);
	if (container)
		hold_signals(1);
	env_named(tmp, name);
	for (int i = 0; i < o->networks.n; i++)	/* its address from now on */
		net_join(o->networks.v[i], name, &o->net_aliases, o->ip);
}

/* linoxs create [OPTIONS] IMAGE [PROGRAM]: docker's create, a container.
 * An environment is made with linoxs environment new NAME IMAGE (env_new). */
int env_create(int argc, char **argv)
{
	struct opts o = { 0 };

	for (int i = 0; i < argc; i++)
		if (!strcmp(argv[i], "--image") || !strncmp(argv[i], "--image=", 8))
			fail("linoxs create makes a container, like docker create. To make a\n"
			     "named, lasting environment, use: linoxs environment new NAME IMAGE");
	int n = parse(&o, argc, argv);
	return container_create(&o, argc - n, argv + n);
}

/* linoxs environment new NAME IMAGE [OPTIONS], and the shorter linoxs env new:
 * a named Linux system that keeps its changes. NAME comes first, then IMAGE,
 * in contrast to create and run, which name a container last (docker's way).
 * IMAGE may also be given as --image, but the two positional words are the
 * documented form. */
int env_new(int argc, char **argv)
{
	struct opts o = { 0 };
	const char *use = "environment new NAME IMAGE [--size SIZE] [OPTIONS]";
	const char *pos[3] = { 0 };
	int np = 0, i = 0;

	while (i < argc) {
		i += parse(&o, argc - i, argv + i);
		if (i < argc) {
			if (np < 3)
				pos[np] = argv[i];
			np++;
			i++;
		}
	}
	const char *name = np > 0 ? pos[0] : NULL;
	const char *image = np > 1 ? pos[1] : o.image;
	if (!name || !image || np > 2 || (np > 1 && o.image && strcmp(o.image, pos[1])))
		fail("usage: linoxs %s", use);
	o.image = image;
	env_free_name(name);
	if (o.health.n)
		fail("health checks are for containers: linoxs create --name NAME [OPTIONS] IMAGE");
	if (o.root || o.disk || o.rm || o.detach || o.cidfile || o.name)
		fail("--root, --disk, --rm, --detach, --cidfile and --name are not for environment new");
	env_make(name, &o, 0, NULL, NULL);
	fprintf(stderr, "linoxs: created environment %s from %s\n", name, o.image);
	return 0;
}

/* linoxs environment ... and the shorter linoxs env ...: the one home for
 * everything to do with environments (decision 0028). The verbs with no docker
 * meaning (new, ls, shell, gui, apps, ssh, copy, backup, restore, up) run their
 * own code; those a container also has (rm, start, stop, restart, update,
 * inspect, cp, share) are handed to docker_word, which already acts on an
 * environment named to it. The env-only verbs are also kept at the top level as
 * shortcuts (linoxs shell, linoxs ls ...); the shared ones are not, so there is
 * no overlap there with the container commands. */
int environment_cmd(int argc, char **argv)
{
	static const struct { const char *w; int (*f)(int, char **); } own[] = {
		{ "new", env_new }, { "ls", env_ls }, { "list", env_ls }, { "run", env_run_cmd },
		{ "shell", env_shell }, { "gui", env_gui }, { "apps", env_apps }, { "ssh", env_ssh },
		{ "copy", env_copy }, { "backup", env_backup }, { "restore", env_restore }, { "up", env_up },
	};
	/* docker's words that mean something for an environment too */
	static const char *const shared[] = { "rm", "start", "stop", "restart", "update", "inspect",
		"cp", "share", "exec", "rename", "export", "diff", "top", "stats", "pause",
		"unpause", "port" };
	if (argc < 1 || !strcmp(argv[0], "-h") || !strcmp(argv[0], "--help"))
		fail("usage: linoxs environment new NAME IMAGE [OPTIONS]  (also: linoxs env ...)\n"
		     "       ls, rm, start, stop, restart, run, shell, gui, apps, ssh, exec, cp, copy,\n"
		     "       backup, restore, up, update, rename, inspect, share, export, diff, top,\n"
		     "       stats, pause, unpause, port");
	env_words = 1;
	for (size_t i = 0; i < sizeof(own) / sizeof(*own); i++)
		if (!strcmp(argv[0], own[i].w)) {
			/* a container is not one */
			if (argc > 1 && (!strcmp(argv[0], "shell") || !strcmp(argv[0], "gui") ||
			    !strcmp(argv[0], "apps") || !strcmp(argv[0], "copy") ||
			    !strcmp(argv[0], "backup"))) {
				int k = 1;
				while (k < argc - 1 && argv[k][0] == '-')
					k++;
				if (env_exists(argv[k]) && is_container(argv[k]))
					fail("%s is a container, not an environment", argv[k]);
			}
			return own[i].f(argc - 1, argv + 1);
		}
	for (size_t i = 0; i < sizeof(shared) / sizeof(*shared); i++)
		if (!strcmp(argv[0], shared[i]))
			return docker_word(argc, argv);
	fail("linoxs environment: %s is not one of its commands (see linoxs env --help)", argv[0]);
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

/* Keep it running, with no program in it. OPTV: options for this start. */
void env_start_keep(const char *name, int nopts, char **optv)
{
	struct opts given = { 0 }, o = { 0 };
	struct buf b = { 0 };
	struct ses_frame f;
	int started;

	parse(&given, nopts, optv);
	saved_options(name, &o);
	parse(&o, nopts, optv);
	stopped_by_hand(name, 0);
	int s = reach(name, &o, &started);
	if (!started && (given.vols.n || given.systemd || given.ports.n || given.mem || given.cpus || given.no_net ||
			 given.mac_files))
		fail("%s is already running: linoxs env stop %s first", name, name);
	put_frame(&b, 0, S_KEEP, 0, NULL, 0);
	send_all(s, &b);
	if (recv(s, &f, sizeof(f), MSG_WAITALL) != sizeof(f))
		fail("%s stopped while starting", name);
	if (f.type == S_FAIL && f.len < 65536) {
		char *t = calloc(1, f.len + 1);
		recv(s, t, f.len, MSG_WAITALL);
		fputs(t, stderr);
		exit(125);
	}
	close(s);
}

/* A compose project's machine: its services first, each with its own stop
 * signal and grace and in the file's order backwards, as `compose stop`
 * does; shutting the machine down alone would give them all SIGTERM at once
 * and 5 s. Nothing if it is not running or is not one of compose's. */
static void stop_services(const char *name)
{
	if (strncmp(name, "compose-", 8) || is_container(name) || !is_up(name))
		return;
	char *self = xasprintf("%s/linoxs", exe_dir());
	fflush(NULL);
	pid_t pid = fork();
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);
		dup2(null, 0);
		execl(self, self, "env", "exec", "-i", "-u", "root", name, "/bin/sh", "-c",
		      "[ ! -x /usr/local/bin/linoxs-compose ] || exec /usr/local/bin/linoxs-compose stop",
		      (char *)NULL);
		_exit(127);
	}
	if (pid > 0)
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
	free(self);
}

/* Stop it and wait until its ports are free too. 0; -1: it did not run;
 * 1: it has not stopped. */
int env_stop_one(const char *name, uint32_t grace, struct ses_stop how)
{
	struct buf b = { 0 };
	char c[256];
	int started, s;

	stop_services(name);
	stopped_by_hand(name, 1);	/* --restart: not again by itself */
	s = reach(name, NULL, &started);
	if (s < 0)
		return -1;
	/* Ours from before it goes: with --rm the name is gone after it. */
	int l = open(file_of(name, "lock"), O_RDWR | O_CLOEXEC);
	put_frame(&b, 0, S_STOP, grace, &how, sizeof(how));
	send_all(s, &b);
	while (read(s, c, sizeof(c)) > 0)
		;
	close(s);
	for (int i = 0; l >= 0 && flock(l, LOCK_EX | LOCK_NB); i++) {
		if (i == 500) {
			fprintf(stderr, "linoxs: %s is still stopping\n", name);
			close(l);
			return 1;
		}
		usleep(10000);
	}
	if (l >= 0)
		close(l);
	return 0;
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

/* All environments and containers, by name */
void env_names(struct list *names)
{
	struct dirent *e;
	DIR *d = opendir(xasprintf("%s/envs", home()));

	while (d && (e = readdir(d)))
		if (env_exists(e->d_name))
			add(names, strdup(e->d_name));
	if (d)
		closedir(d);
	if (names->n)
		qsort(names->v, (size_t)names->n, sizeof(*names->v), by_name);
}

/* What its keeper says of it; 0: it does not run */
int env_info(const char *name, struct ses_info *out)
{
	int s = sock(name, 0), ok;
	struct ses_frame hello;
	struct { struct ses_frame f; struct ses_info i; } inf;
	struct buf b = { 0 };
	struct timeval tv = { .tv_sec = 2 };

	if (s < 0)
		return 0;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	put_frame(&b, 0, S_INFO, 0, NULL, 0);
	signal(SIGPIPE, SIG_IGN);
	send_all(s, &b);
	ok = recv(s, &hello, sizeof(hello), MSG_WAITALL) == sizeof(hello) &&
		recv(s, &inf, sizeof(inf), MSG_WAITALL) == sizeof(inf) && inf.f.type == S_INFO;
	close(s);
	if (ok)
		*out = inf.i;
	return ok;
}

/* What NAME's machine takes of the Mac's memory: each page of its memory once,
 * without those that Linux has given back. Not the process's footprint, which
 * is what Activity Monitor shows: that counts a page again for each place where
 * the process has it mapped (the kernel's and the programs'), so it can say 16
 * GB for a machine of 12 that uses 9. INF is its answer to env_info(). */
static long long env_memory(const char *name, const struct ses_info *inf)
{
	enum { ASK = 65536, SOME = 16 };	/* pages at a time */
	static int is[ASK];
	struct ses_frame hello;
	struct timeval tv = { .tv_sec = 2 };
	struct rusage_info_v4 ru;
	struct buf b = { 0 };
	struct stat st;
	long long pages = -1;
	int s = sock(name, 0), fd = -1;

	if (s >= 0) {
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		put_frame(&b, 0, S_MEMORY, 0, NULL, 0);
		send_all(s, &b);
		if (recv(s, &hello, sizeof(hello), MSG_WAITALL) == sizeof(hello))
			fd = receive_fd(s, 0);
		close(s);
	}
	/* Mapped to ask about it; nothing is read */
	if (fd >= 0 && !fstat(fd, &st) && st.st_size > 0) {
		mach_vm_size_t page = (mach_vm_size_t)getpagesize(), size = (mach_vm_size_t)st.st_size, at = 0;
		/* Of a large one, 16 pages in every 128: all of 12 GB took 0.3 s,
		 * and the Mac app asks every few seconds */
		mach_vm_size_t part = size > 1ULL << 30 ? 8 : 1;
		void *m = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
		for (pages = m == MAP_FAILED ? -1 : 0; pages >= 0 && at < size; ) {
			mach_vm_size_t n = (size - at) / page < ASK ? (size - at) / page : ASK, got = n;
			if (part > 1 && n > SOME)
				n = got = SOME;
			if (!n)
				break;
			if (mach_vm_page_range_query(mach_task_self(), (mach_vm_address_t)m + at, n * page,
						     (mach_vm_address_t)is, &got) || !got) {
				pages = -1;
				break;
			}
			for (mach_vm_size_t i = 0; i < got; i++)
				pages += (is[i] & (VM_PAGE_QUERY_PAGE_PRESENT | VM_PAGE_QUERY_PAGE_PAGED_OUT)) &&
					 !(is[i] & VM_PAGE_QUERY_PAGE_REUSABLE);
			at += got * part * page;
		}
		if (pages > 0)
			pages *= part;
		if (m != MAP_FAILED)
			munmap(m, size);
	}
	if (fd >= 0)
		close(fd);
	if (pages >= 0)
		return pages * getpagesize();
	return proc_pid_rusage(inf->vm_pid, RUSAGE_INFO_V4, (rusage_info_t *)&ru) ? 0 : (long long)ru.ri_phys_footprint;
}

/* For programs (the Mac app): one line of JSON for all */
static int env_ls_json(void)
{
	struct list names = { 0 };
	struct js *all = js_arr();
	struct buf b = { 0 };

	env_names(&names);
	for (int i = 0; i < names.n; i++) {
		if (is_container(names.v[i]))
			continue;
		const char *n = names.v[i], *img = read_line(file_of(n, "image"));
		const char *desk = read_line(file_of(n, "desktop"));
		struct ses_info inf;
		struct js *e = js_obj();
		int up = env_info(n, &inf);

		js_set(e, "Name", js_str(n));
		js_set(e, "Image", img ? js_str(img) : js_null());
		js_set(e, "State", js_str(!up ? "stopped" : is_paused(n) ? "paused" : "running"));
		js_set(e, "Programs", js_num(up ? inf.programs : 0));
		js_set(e, "Memory", js_num(up ? env_memory(n, &inf) : 0));
		js_set(e, "Disk", js_num(own_bytes(file_of(n, "disk.ext4"))));
		struct stat ds;		/* how far it can fill: --size */
		js_set(e, "DiskSize", js_num(stat(file_of(n, "disk.ext4"), &ds) ? 0 : ds.st_size));
		js_set(e, "Desktop", desk ? js_str(desk) : js_null());
		struct opts o = { 0 };
		saved_options(n, &o);
		/* What it has from its next start (update -m, --cpus). Not
		 * cpu_count() for what is saved: it fails for more than there are */
		double cpus = o.cpus ? strtod(o.cpus, NULL) : cpu_count(NULL);
		js_set(e, "MemorySize", js_num(mem_bytes(o.mem ? o.mem : DEFAULT_MEM)));
		js_set(e, "Cpus", js_num((long)cpus + (cpus > (long)cpus)));
		js_set(e, "Systemd", js_bool(o.systemd));
		js_set(e, "MacFiles", js_bool(o.mac_files > 0));
		js_add(all, e);
	}
	js_print(&b, all, -1);
	put(&b, "\n", 1);
	fwrite(b.s, 1, b.len, stdout);
	return 0;
}

int env_ls(int argc, char **argv)
{
	struct list names = { 0 };

	if (argc == 2 && (!strcmp(argv[0], "--format") || !strcmp(argv[0], "-f")) && !strcmp(argv[1], "json"))
		return env_ls_json();
	if (argc)
		fail("usage: linoxs ls [--format json]");
	env_names(&names);
	printf("%-20s %-28s %-22s %8s %8s\n", "NAME", "IMAGE", "STATUS", "MEMORY", "DISK");
	for (int i = 0; i < names.n; i++) {
		const char *n = names.v[i], *img = read_line(file_of(n, "image"));
		const char *status = "stopped", *mem = "-";
		if (is_container(n))
			continue;	/* linoxs ps */
		if (!strncmp(n, "compose-", 8) && !access(file_of(n, "compose"), F_OK))
			continue;	/* linoxs compose ls */
		struct ses_info inf;

		if (env_info(n, &inf)) {
			status = xasprintf("running, %d program%s", inf.programs, inf.programs == 1 ? "" : "s");
			if (is_paused(n))
				status = "paused";
			mem = size_text(env_memory(n, &inf));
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

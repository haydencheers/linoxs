// SPDX-License-Identifier: GPL-2.0
/*
 * The Linux end of `linoxs gui` (decision 0013): a Wayland socket for the
 * program, whose connections go over standard input and output to the
 * compositor on the Mac (windows.h). It runs as the program's user.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "init.h"
#include "windows.h"
#include "../../kernel/overlay/arch/um/include/shared/linoxs/share.h"

#define MAX_CLIENTS 64
#define MAX_FDS 28		/* in one message, as libwayland */
#define MAX_WAIT (8 << 20)	/* bytes that a client may leave unread */

struct out {			/* bytes for a client, and descriptors with them */
	char *b;
	size_t len, at;
	int fd[MAX_FDS], nfd;
	struct out *next;
};

static struct client {
	uint32_t id;
	int fd, gpu;		/* GPU: its bytes are for linoxs-gpu */
	pid_t pid;
	struct out *first, *last;
	size_t waiting;
	int held[MAX_FDS], nheld;	/* for its next W_DATA */
} clients[MAX_CLIENTS];

enum kind { MEMORY, PIPE_OUT, PIPE_IN, EVENT };
static struct thing {		/* a descriptor with a number */
	uint32_t id;
	enum kind kind;
	int fd, share;
	char *b;		/* PIPE_OUT: to write */
	size_t len;
	int last;
	struct thing *next;
} *things;

static uint32_t next_id = 1;
static char dir[64];
static int gpu_fd = -1;		/* the listening socket for Venus */

/* X11, for programs that know nothing else: two sockets, as X has them, and on
 * the first connection xwayland-satellite, which starts the environment's
 * Xwayland and makes its windows Wayland's. It comes from the Mac. */
static int x_fd[2] = { -1, -1 }, x_num;
static enum { X_NONE, X_WAITS, X_ASKED, X_RUNS } x_is;
static char **run_env;			/* the program's environment */
static int lock_fd = -1;		/* wayland-0.lock, held */
static pid_t x_pid;
static char *x_tar;
static size_t x_len;

static void put(const void *p, size_t n)
{
	while (n) {
		ssize_t r = write(1, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;		/* reading will tell us */
		p = (const char *)p + r;
		n -= (size_t)r;
	}
}

static void frame(uint32_t type, uint32_t id, uint32_t arg, const void *p, size_t len)
{
	struct win_frame f = { type, id, arg, (uint32_t)len };

	put(&f, sizeof(f));
	put(p, len);
}

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *f)
{
	(void)st;
	(void)type;
	(void)f;
	remove(path);
	return 0;
}

/* ---- programs of their own: another Mac app (W_SPLIT) ---- */

/* A program can open several connections (GTK 4 tries its renderers, each
 * with one of its own): all of them go to the one Mac app. */
#define MAX_HELD 8
#define MAX_MORE 8
static struct held {
	int fd, lfd;			/* the program's connection; where the other relay asks */
	int more[MAX_MORE], nmore;	/* its later ones, until then */
	pid_t pid;
	uint32_t id;
	time_t since;
	char path[64];
} held[MAX_HELD];
static struct passed {			/* handed over: later connections follow */
	pid_t pid;
	int c;
} passed[MAX_HELD];
static pid_t handed[64];		/* given away: not ours to end */
static int n_handed, split_ok = -1;
static int adopt_fds[1 + MAX_MORE], n_adopt;	/* LINOXS_ADOPT: the connections we took on, */
static int adopt_ctl = -1;		/* where more of them come, */
static pid_t adopt_pid;			/* and their program */
static pid_t bus_pid;			/* the session's D-Bus, if we started it */
static int take_fds[1 + MAX_MORE], n_take;	/* held, and kept here after all */
static pid_t take_pid;
static int send_fds(int c, pid_t pid, const int *fds, int n);
static char first_id[256];		/* the entry of the first program with a window */

static pid_t parent_of(pid_t pid, pid_t *group)
{
	char path[64], b[512], *p;
	int up = 0, pg = 0;

	snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
	FILE *f = fopen(path, "re");
	if (!f)
		return 0;
	size_t n = fread(b, 1, sizeof(b) - 1, f);
	fclose(f);
	b[n] = 0;
	p = strrchr(b, ')');
	if (!p || sscanf(p + 2, "%*c %d %d", &up, &pg) != 2)
		return 0;
	if (group)
		*group = pg;
	return up;
}

static int is_handed(pid_t p)
{
	for (int depth = 0; p > 1 && depth < 64; depth++) {
		for (int i = 0; i < n_handed; i++)
			if (handed[i] == p)
				return 1;
		p = parent_of(p, NULL);
	}
	return 0;
}

static int handed_alive(void)
{
	for (int i = 0; i < n_handed; i++)
		if (!kill(handed[i], 0) || errno == EPERM)
			return 1;
	return 0;
}

/* kill(0, SIGTERM), but for programs given to another relay, and theirs; and
 * the session's D-Bus while they are there (GTK's programs end without it) */
static void end_ours(void)
{
	if (!handed_alive()) {
		kill(0, SIGTERM);
		return;
	}
	DIR *d = opendir("/proc");
	struct dirent *e;
	pid_t me = getpid(), group = getpgrp(), pg;
	while (d && (e = readdir(d))) {
		pid_t pid = atoi(e->d_name);
		if (pid > 1 && pid != me && pid != bus_pid && parent_of(pid, &pg) && pg == group && !is_handed(pid))
			kill(pid, SIGTERM);
	}
	if (d)
		closedir(d);
}

static void leave(int status) __attribute__((noreturn));
static void leave(int status)
{
	struct timespec tick = { 0, 20000000 };

	signal(SIGTERM, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	end_ours();			/* our session: the program and what it started */
	if (adopt_pid > 0)
		kill(adopt_pid, SIGTERM);	/* the program whose windows we took on */
	for (int i = 0; i < 50; i++) {
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
		if (waitpid(-1, NULL, WNOHANG) < 0)
			break;
		nanosleep(&tick, NULL);
	}
	/* Sockets and the like, as a login's: gone with it. Not into a file
	 * system that something has mounted there (gvfs does). Not while
	 * programs given to another relay use them: they are left, as is
	 * the D-Bus, until the environment stops. */
	if (!handed_alive())
		nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
	if (x_is != X_NONE) {
		char path[64];
		snprintf(path, sizeof(path), "/tmp/.X11-unix/X%d", x_num);
		unlink(path);
	}
	_exit(status);
}

/* ---- descriptors ---- */

static char **with(char **env, const char *name, const char *value, int replace);

static struct thing *find(uint32_t id)
{
	for (struct thing *t = things; t; t = t->next)
		if (t->id == id)
			return t;
	return NULL;
}

static struct thing *thing(uint32_t id, enum kind kind, int fd)
{
	struct thing *t = calloc(1, sizeof(*t));

	if (!t)
		leave(1);
	*t = (struct thing){ .id = id, .kind = kind, .fd = fd, .share = -1, .next = things };
	things = t;
	return t;
}

static void forget(struct thing *t)
{
	for (struct thing **p = &things; *p; p = &(*p)->next)
		if (*p == t) {
			*p = t->next;
			break;
		}
	if (t->fd >= 0)
		close(t->fd);
	if (t->share >= 0)
		close(t->share);
	free(t->b);
	free(t);
}

/* Tell the Mac where SIZE bytes of T are in the machine's memory. */
static void share(struct thing *t, uint32_t client, uint64_t size)
{
	long page = sysconf(_SC_PAGESIZE);
	uint32_t n = (uint32_t)((size + (uint64_t)page - 1) / (uint64_t)page);
	char *msg = calloc(1, 8 + (size_t)n * 4);
	struct stat st;
	void *at;

	/* A file shorter than it says would end us with SIGBUS, not its owner */
	if (!msg || fstat(t->fd, &st) || !size || size > 1u << 30 || (uint64_t)st.st_size < size) {
		free(msg);
		frame(W_MEMORY, t->id, client, &(uint64_t){ 0 }, 8);
		return;
	}
	at = mmap(NULL, size, PROT_READ, MAP_SHARED, t->fd, 0);
	if (t->share >= 0)
		close(t->share);
	t->share = open("/dev/linoxs-share", O_RDWR | O_CLOEXEC);
	struct linoxs_share s = { .addr = (uintptr_t)at, .npages = n, .pages = (uintptr_t)(msg + 8) };
	if (at == MAP_FAILED || t->share < 0 || ioctl(t->share, LINOXS_SHARE_PAGES, &s)) {
		fprintf(stderr, "linoxs: cannot share a window's memory: %s\n", strerror(errno));
		frame(W_MEMORY, t->id, client, &(uint64_t){ 0 }, 8);
	} else {
		memcpy(msg, &size, 8);
		frame(W_MEMORY, t->id, client, msg, 8 + (size_t)n * 4);
	}
	if (at != MAP_FAILED)
		munmap(at, size);	/* the pins hold the pages */
	free(msg);
}

static void pipe_write(struct thing *t)
{
	while (t->len) {
		ssize_t n = write(t->fd, t->b, t->len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return;
		if (n < 0) {		/* nobody reads it any more */
			t->len = 0;
			t->last = 1;
			break;
		}
		t->len -= (size_t)n;
		memmove(t->b, t->b + n, t->len);
	}
	if (t->last)
		forget(t);
}

/* ---- clients ---- */

static struct client *client_of(uint32_t id)
{
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i].fd >= 0 && clients[i].id == id)
			return &clients[i];
	return NULL;
}

static void drop(struct client *c, int tell)
{
	for (struct out *o = c->first, *n; o; o = n) {
		n = o->next;
		while (o->nfd)
			close(o->fd[--o->nfd]);
		free(o->b);
		free(o);
	}
	while (c->nheld)
		close(c->held[--c->nheld]);
	close(c->fd);
	if (tell)
		frame(W_GONE, c->id, 0, NULL, 0);
	*c = (struct client){ .fd = -1 };
}

/* 0, or -1: it has gone */
static int client_write(struct client *c)
{
	struct out *o;

	while ((o = c->first)) {
		union { struct cmsghdr h; char b[CMSG_SPACE(MAX_FDS * sizeof(int))]; } ctl;
		struct iovec v = { o->b + o->at, o->len - o->at };
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };

		if (o->nfd) {
			m.msg_control = &ctl;
			m.msg_controllen = CMSG_SPACE((size_t)o->nfd * sizeof(int));
			memset(&ctl, 0, sizeof(ctl));
			ctl.h.cmsg_len = CMSG_LEN((size_t)o->nfd * sizeof(int));
			ctl.h.cmsg_level = SOL_SOCKET;
			ctl.h.cmsg_type = SCM_RIGHTS;
			memcpy(CMSG_DATA(&ctl.h), o->fd, (size_t)o->nfd * sizeof(int));
		}
		ssize_t n = sendmsg(c->fd, &m, MSG_NOSIGNAL | MSG_DONTWAIT);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return errno == EAGAIN ? 0 : -1;
		while (o->nfd)
			close(o->fd[--o->nfd]);
		o->at += (size_t)n;
		c->waiting -= (size_t)n;
		if (o->at < o->len)
			continue;
		c->first = o->next;
		if (!c->first)
			c->last = NULL;
		free(o->b);
		free(o);
	}
	return 0;
}

/* 0, or -1: it has gone */
static int client_read(struct client *c)
{
	static char b[65536];
	union { struct cmsghdr h; char b[CMSG_SPACE(MAX_FDS * sizeof(int))]; } ctl;
	struct iovec v = { b, sizeof(b) };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &ctl, .msg_controllen = sizeof(ctl) };
	ssize_t n = recvmsg(c->fd, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);

	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return 0;
	if (n <= 0)
		return -1;
	for (struct cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
		if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS)
			continue;
		for (size_t i = 0; i < (h->cmsg_len - CMSG_LEN(0)) / sizeof(int); i++) {
			struct stat st = { 0 };
			int fd;
			memcpy(&fd, CMSG_DATA(h) + i * sizeof(int), sizeof(fd));
			fstat(fd, &st);
			uint32_t id = next_id++ & 0x7fffffff;
			if (S_ISREG(st.st_mode)) {
				share(thing(id, MEMORY, fd), c->id, (uint64_t)st.st_size);
			} else {
				fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
				thing(id, PIPE_OUT, fd);
				frame(W_PIPE, id, c->id, NULL, 0);
			}
		}
	}
	frame(W_DATA, c->id, 0, b, (size_t)n);
	return 0;
}

static void hold(struct client *c, int fd)
{
	if (c && c->nheld < MAX_FDS)
		c->held[c->nheld++] = fd;
	else
		close(fd);
}

/* ---- icons ---- */

/* Where programs' .desktop files and icons are */
static char mine[512];
static const char *const data[] = { mine, "/usr/local/share", "/usr/share", "/var/lib/flatpak/exports/share" };
#define NSHARE (sizeof(data) / sizeof(*data))

/* The value of KEY in the first part of a .desktop file; "" if there is none */
static void desktop_key(FILE *f, const char *key, char *v, size_t size)
{
	char line[1024];
	size_t n = strlen(key);
	int part = 0;

	*v = 0;
	rewind(f);
	while (fgets(line, sizeof(line), f)) {
		if (*line == '[' && part++)
			return;
		if (strncmp(line, key, n) || line[n] != '=')
			continue;
		line[strcspn(line, "\r\n")] = 0;
		snprintf(v, size, "%s", line + n + 1);
		return;
	}
}

/* Does this .desktop file belong to windows with the id APP? Not all programs
 * take the file's name for it, as they should. */
static int desktop_is(const char *dir, const char *file, const char *app, char *icon, size_t size)
{
	char path[1536], class[256];
	size_t n = strlen(file);
	FILE *f;
	int is;

	if (n < 9 || strcmp(file + n - 8, ".desktop"))
		return 0;
	snprintf(path, sizeof(path), "%s/%s", dir, file);
	if (!(f = fopen(path, "re")))
		return 0;
	is = strlen(app) == n - 8 && !strncasecmp(file, app, n - 8);
	if (!is) {
		desktop_key(f, "StartupWMClass", class, sizeof(class));
		is = !strcasecmp(class, app);
	}
	if (is)
		desktop_key(f, "Icon", icon, size);
	fclose(f);
	return is && *icon;
}

static void icon_file(const char *path)
{
	struct stat st;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	char *b = NULL;
	ssize_t n = 0;

	if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < WIN_MAX &&
	    (b = malloc((size_t)st.st_size)))
		n = read(fd, b, (size_t)st.st_size);
	frame(W_ICON, 0, 0, b, n > 0 ? (size_t)n : 0);
	free(b);
	if (fd >= 0)
		close(fd);
}

/* ICON: a name in the themes, or a file */
static void send_named(const char *icon)
{
	/* A large picture, else one that can be drawn at any size, else a small one */
	static const char *const places[] = {
		"icons/hicolor/512x512/apps/%s.png", "icons/hicolor/256x256/apps/%s.png",
		"icons/hicolor/scalable/apps/%s.svg", "icons/hicolor/128x128/apps/%s.png",
		"icons/Adwaita/scalable/apps/%s.svg", "icons/breeze/apps/48/%s.svg",
		"icons/hicolor/96x96/apps/%s.png", "icons/hicolor/64x64/apps/%s.png",
		"icons/hicolor/48x48/apps/%s.png", "pixmaps/%s.svg", "pixmaps/%s.png",
		"icons/hicolor/32x32/apps/%s.png",
	};
	char path[1536], rest[768];

	if (*icon == '/') {
		icon_file(icon);
		return;
	}
	if (!*icon || strchr(icon, '/'))
		goto none;
	for (size_t i = 0; i < sizeof(places) / sizeof(*places); i++)
		for (size_t d = 0; d < NSHARE; d++) {
			snprintf(rest, sizeof(rest), places[i], icon);
			snprintf(path, sizeof(path), "%s/%s", data[d], rest);
			if (!access(path, R_OK)) {
				icon_file(path);
				return;
			}
		}
none:
	frame(W_ICON, 0, 0, NULL, 0);
}

static void send_icon(const char *app)
{
	char path[1024], icon[512] = "";

	if (!*app || strchr(app, '/')) {
		send_named("");
		return;
	}
	for (size_t d = 0; d < NSHARE && !*icon; d++) {
		snprintf(path, sizeof(path), "%s/applications", data[d]);
		DIR *at = opendir(path);
		struct dirent *e;
		while (at && (e = readdir(at)))
			if (desktop_is(path, e->d_name, app, icon, sizeof(icon)))
				break;
		if (at)
			closedir(at);
	}
	send_named(*icon ? icon : app);
}

/* ---- the program's .desktop file ---- */

#define MAX_WORDS 32
#define MAX_ACTIONS 16

static struct entry {
	char id[256], icon[512], categories[512], types[1024];
	char *open[MAX_WORDS + 1];	/* Exec with its %f, %F, %u and %U */
	struct action {
		char key[64], name[256];
		char *argv[MAX_WORDS + 1];
	} a[1 + MAX_ACTIONS];		/* the first: the program itself */
	int n;				/* of a; 0: there is no entry */
	int elsewhere;			/* for a terminal, for one desktop, or its program is not there */
} mine_is;

/* Exec's words: "..." with \ in it, %f and the like left out as we open
 * nothing, and flatpak's @@ around them too. FILES: keep %f, %F, %u and %U,
 * for the Mac to put files in (W_RUN). */
static void split_as(const char *s, char **argv, int files)
{
	int n = 0;

	while (n < MAX_WORDS) {
		char w[1024];
		size_t k = 0;
		int quoted = 0, any = 0, field = 0;

		s += strspn(s, " \t");
		if (!*s)
			break;
		for (; *s && (quoted || (*s != ' ' && *s != '\t')); s++) {
			char c = *s;
			any = 1;
			if (c == '"') {
				quoted = !quoted;
				continue;
			}
			if (c == '\\' && s[1]) {
				c = *++s;
			} else if (c == '%' && s[1]) {
				if (*++s != '%') {
					field = 1;
					if (files && strchr("fFuU", *s) && k < sizeof(w) - 2) {
						w[k++] = '%';
						w[k++] = *s;
					}
					continue;
				}
			}
			if (k < sizeof(w) - 1)
				w[k++] = c;
		}
		w[k] = 0;
		if (any && !(field && !k) && strncmp(w, "@@", 2))
			argv[n++] = strdup(w);
	}
	argv[n] = NULL;
}

static void split(const char *s, char **argv)
{
	split_as(s, argv, 0);
}

static const char *base(const char *p)
{
	return strrchr(p, '/') ? strrchr(p, '/') + 1 : p;
}

/* Is E what ARGV starts? The lower the better, below 0: no. Words of Exec that
 * are no options must be in ARGV (flatpak run NAME, python3 FILE); options that
 * are not count against it (thunar --bulk-rename is not plain thunar). */
/* The program file that a process runs, when known (split_off): then an entry
 * also fits under another name of the same file. D-Bus starts Thunar as
 * /usr/bin/Thunar, a link to the thunar of its entry. */
static char exe_known[1024];

static int same_file(const char *word)
{
	static const char *const dirs[] = { "/usr/local/bin", "/usr/bin", "/bin", "/usr/local/sbin", "/usr/sbin", "/usr/games" };
	char path[1024], real[1024];

	if (!*exe_known)
		return 0;
	for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
		if (*word == '/')
			snprintf(path, sizeof(path), "%s", word);
		else
			snprintf(path, sizeof(path), "%s/%s", dirs[i], word);
		if (realpath(path, real) && !strcmp(real, exe_known))
			return 1;
		if (*word == '/')
			break;
	}
	return 0;
}

static int fits(const struct entry *e, char **argv)
{
	char *const *w = e->a[0].argv;
	int bad = 0;

	if (!w[0] || (strcmp(base(w[0]), base(argv[0])) && !same_file(w[0])))
		return -1;
	for (int i = 1; w[i]; i++) {
		int there = 0;
		for (int k = 1; argv[k]; k++)
			there |= !strcmp(w[i], argv[k]);
		if (!there && *w[i] != '-')
			return -1;
		bad += !there;
	}
	return bad;
}

static void free_entry(struct entry *e)
{
	for (int i = 0; i < e->n; i++)
		for (int k = 0; e->a[i].argv[k]; k++)
			free(e->a[i].argv[k]);
	for (int k = 0; e->open[k]; k++)
		free(e->open[k]);
	memset(e, 0, sizeof(*e));
}

static int read_entry(const char *dir, const char *file, struct entry *e, char **env)
{
	char path[1536], line[4096], order[1024] = "";
	size_t n = strlen(file);
	struct action *a = NULL;
	int use = 1;
	FILE *f;

	memset(e, 0, sizeof(*e));
	snprintf(path, sizeof(path), "%s/%s", dir, file);
	if (n < 9 || n - 8 >= sizeof(e->id) || strcmp(file + n - 8, ".desktop") || !(f = fopen(path, "re")))
		return -1;
	snprintf(e->id, sizeof(e->id), "%.*s", (int)(n - 8), file);
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (*line == '[') {
			a = NULL;
			if (!strcmp(line, "[Desktop Entry]") && !e->n) {
				a = &e->a[e->n++];
			} else if (!strncmp(line, "[Desktop Action ", 16) && e->n && e->n <= MAX_ACTIONS) {
				a = &e->a[e->n++];
				snprintf(a->key, sizeof(a->key), "%.*s", (int)strcspn(line + 16, "]"), line + 16);
			}
			continue;
		}
		char *v = strchr(line, '=');
		if (!a || !v)
			continue;
		for (char *end = v; end > line && (end[-1] == ' ' || end[-1] == '\t'); )
			*--end = 0;
		*v++ = 0;
		v += strspn(v, " \t");
		if (!strcmp(line, "Name"))
			snprintf(a->name, sizeof(a->name), "%s", v);
		else if (!strcmp(line, "Exec") && !a->argv[0]) {
			split(v, a->argv);
			if (a == e->a)
				split_as(v, e->open, 1);
		}
		else if (a != e->a)
			;
		else if (!strcmp(line, "Icon"))
			snprintf(e->icon, sizeof(e->icon), "%s", v);
		else if (!strcmp(line, "MimeType"))
			snprintf(e->types, sizeof(e->types), "%s", v);
		else if (!strcmp(line, "Categories"))
			snprintf(e->categories, sizeof(e->categories), "%s", v);
		else if (!strcmp(line, "Actions"))
			snprintf(order, sizeof(order), ";%s;", v);
		else if ((!strcmp(line, "Terminal") && !strcmp(v, "true")) || !strcmp(line, "OnlyShowIn") ||
			 (!strcmp(line, "TryExec") && env && !in_path(v, env)))
			e->elsewhere = 1;
		else if ((!strcmp(line, "Type") && strcmp(v, "Application")) ||
			 ((!strcmp(line, "NoDisplay") || !strcmp(line, "Hidden")) && !strcmp(v, "true")))
			use = 0;
	}
	fclose(f);
	/* Only the actions that it lists */
	for (int i = 1; i < e->n; i++) {
		char key[80];
		snprintf(key, sizeof(key), ";%s;", e->a[i].key);
		if (strstr(order, key) && *e->a[i].name && e->a[i].argv[0])
			continue;
		for (int k = 0; e->a[i].argv[k]; k++)
			free(e->a[i].argv[k]);
		memmove(&e->a[i], &e->a[i + 1], (size_t)(e->n - i - 1) * sizeof(*e->a));
		memset(&e->a[--e->n], 0, sizeof(*e->a));
		i--;
	}
	if (use && e->n && *e->a[0].name && e->a[0].argv[0])
		return 0;
	free_entry(e);
	return -1;
}

/* The entry that ARGV is best of, into OUT (n 0: none) */
static void best_entry(char **argv, struct entry *out)
{
	static struct entry e;
	char path[1024];
	int best = -1;

	for (size_t d = 0; d < NSHARE; d++) {
		snprintf(path, sizeof(path), "%s/applications", data[d]);
		DIR *at = opendir(path);
		struct dirent *f;
		while (at && (f = readdir(at))) {
			if (read_entry(path, f->d_name, &e, NULL))
				continue;
			int bad = fits(&e, argv);
			/* The same each time, whatever the directory's order */
			if (bad >= 0 && (best < 0 || bad < best || (bad == best && strcmp(e.id, out->id) < 0))) {
				free_entry(out);
				*out = e;
				best = bad;
			} else {
				free_entry(&e);
			}
		}
		if (at)
			closedir(at);
	}
}

static void find_entry(char **argv)
{
	best_entry(argv, &mine_is);
}

static void send_entry(void)
{
	static char b[65536];
	struct entry *e = &mine_is;
	char count[12];
	size_t n = 0;
	int words = 0;

	if (e->n) {
		while (e->a[0].argv[words])
			words++;
		snprintf(count, sizeof(count), "%d", words);
#define ADD(s) (n += (size_t)snprintf(b + n, sizeof(b) - n, "%s", s) + 1)
		ADD(e->id);
		ADD(e->a[0].name);
		ADD(e->categories);
		ADD(count);
		for (int i = 0; i < words; i++)
			ADD(e->a[0].argv[i]);
		for (int i = 1; i < e->n; i++)
			ADD(e->a[i].name);
		/* Newer: after a word that no action has as its name, what it
		 * opens and how (W_RUN) */
		ADD("\001");
		ADD(e->types);
		for (words = 0; e->open[words]; words++)
			;
		snprintf(count, sizeof(count), "%d", words);
		ADD(count);
		for (int i = 0; i < words; i++)
			ADD(e->open[i]);
#undef ADD
	}
	frame(W_APP, 0, 0, b, n);
	send_named(e->icon);
}

/* ---- linoxs apps ---- */

int serve_apps;				/* sessions.c: no program, but this */

static void find_mine(char **env)
{
	for (char **v = env; *v; v++)
		if (!strncmp(*v, "HOME=", 5))
			snprintf(mine, sizeof(mine), "%s/.local/share", *v + 5);
}

/* For each program with windows W_APP and W_ICON; an empty W_APP is the end.
 * A user's own file comes before the system's of the same name. */
void list_apps(char **env)
{
	char (*seen)[256] = NULL, path[1024];
	size_t n = 0;

	find_mine(env);
	for (size_t d = 0; d < NSHARE; d++) {
		snprintf(path, sizeof(path), "%s/applications", data[d]);
		DIR *at = opendir(path);
		struct dirent *f;
		while (at && (f = readdir(at))) {
			size_t i = 0;
			while (i < n && strcmp(seen[i], f->d_name))
				i++;
			if (i < n || *f->d_name == '.')
				continue;
			void *more = realloc(seen, (n + 1) * sizeof(*seen));
			if (!more)
				_exit(1);
			seen = more;
			snprintf(seen[n++], sizeof(*seen), "%s", f->d_name);
			if (read_entry(path, f->d_name, &mine_is, env))
				continue;
			if (!mine_is.elsewhere && in_path(mine_is.a[0].argv[0], env))
				send_entry();
			free_entry(&mine_is);
		}
		if (at)
			closedir(at);
	}
	frame(W_APP, 0, 0, NULL, 0);
	_exit(0);
}

/* Changes when a package brings or takes away a program. Never 0. */
uint64_t programs_stamp(void)
{
	uint64_t h = 0xcbf29ce484222325;
	char path[1024];
	struct stat st;

	for (size_t d = 1; d < NSHARE; d++) {
		snprintf(path, sizeof(path), "%s/applications", data[d]);
		if (stat(path, &st))
			memset(&st, 0, sizeof(st));
		h = (h ^ (uint64_t)st.st_ino) * 0x100000001b3;
		h = (h ^ (uint64_t)st.st_mtim.tv_sec) * 0x100000001b3;
		h = (h ^ (uint64_t)st.st_mtim.tv_nsec) * 0x100000001b3;
	}
	return h | 1;
}

/* As the program: no descriptor of ours, its output for the terminal */
static void as_program(void)
{
	for (int i = 3; i < 1024; i++)
		close(i);
	int null = open("/dev/null", O_RDONLY);
	dup2(null, 0);
	dup2(2, 1);
	if (null > 2)
		close(null);
}

/* Action I of the entry, or WORDS (P, LEN): each with its 0 */
static void run_action(uint32_t i, const char *p, size_t len)
{
	char *words[256];
	int n = 0;

	for (size_t at = 0; at < len && n < 255; at += strnlen(p + at, len - at) + 1)
		words[n++] = (char *)p + at;
	words[n] = NULL;
	if (!n && i >= (uint32_t)mine_is.n)
		return;
	if (len && (!n || p[len - 1]))
		return;
	if (fork())
		return;
	signal(SIGPIPE, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	as_program();
	char **argv = n ? words : mine_is.a[i].argv;
	environ = run_env;
	execvp(argv[0], argv);
	fprintf(stderr, "linoxs: %s: %s\n", argv[0], strerror(errno));
	_exit(127);
}

/* A D-Bus of this session's own, at an address that its actions can have too
 * (dbus-run-session keeps it to the one program). */
static void join_bus(const char *path);
static pid_t bus_pid;

static char **start_bus(char **env)
{
	static const char prog[] = "/usr/bin/dbus-daemon";
	char at[128], c;
	int p[2], ok = 0;

	for (char **v = env; *v; v++)
		if (!strncmp(*v, "DBUS_SESSION_BUS_ADDRESS=", 25)) {
			if (!strncmp(*v + 25, "unix:path=", 10))
				join_bus(strndup(*v + 35, strcspn(*v + 35, ",;")));
			return env;
		}
	if (access(prog, X_OK) || pipe(p))
		return env;
	snprintf(at, sizeof(at), "unix:path=%s/bus", dir);
	pid_t pid = bus_pid = fork();
	if (!pid) {
		char a[160];
		int null = open("/dev/null", O_RDWR);
		dup2(p[1], 3);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);		/* it tells of each service that it starts */
		for (int i = 4; i < 1024; i++)
			close(i);
		snprintf(a, sizeof(a), "--address=%s", at);
		environ = env;
		execl(prog, prog, "--session", "--nofork", "--nopidfile", "--print-address=3", a, (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	while (pid > 0 && read(p[0], &c, 1) == 1 && !ok)	/* it listens now */
		ok = c == '\n';
	close(p[0]);
	if (!ok)
		return env;
	join_bus(at + strlen("unix:path="));
	return with(env, "DBUS_SESSION_BUS_ADDRESS", at, 1);
}

/* ---- our own connection to it, for the menus (window/menus.m) ---- */

static int bus_fd = -1;

/* Call MEMBER of the bus itself; NAME: RequestName's, or NULL */
static int bus_ask(const char *member, const char *name, uint32_t serial)
{
	struct msg body = { .n = 0 }, m = { .b = { 'l', 1, 0, 1 }, .n = 4 };

	if (name) {
		m_str(&body, name);
		/* Where several share a bus, the first one has the name, and the
		 * others get it after that; until then it tells them (menus.m). */
		m_u32(&body, 0);
	}
	m_u32(&m, (uint32_t)body.n);
	m_u32(&m, serial);
	m_u32(&m, 0);
	m_field(&m, 1, 'o', "/org/freedesktop/DBus");
	m_field(&m, 2, 's', "org.freedesktop.DBus");
	m_field(&m, 3, 's', member);
	m_field(&m, 6, 's', "org.freedesktop.DBus");
	if (name)
		m_field(&m, 8, 'g', "su");
	uint32_t fields = (uint32_t)m.n - 16;
	memcpy(m.b + 12, &fields, 4);
	m_pad(&m, 8);
	memcpy(m.b + m.n, body.b, body.n);
	m.n += body.n;
	return write(bus_fd, m.b, m.n) == (ssize_t)m.n ? 0 : -1;
}

static int bus_take(void *p, size_t n)
{
	return recv(bus_fd, p, n, MSG_WAITALL) == (ssize_t)n ? 0 : -1;
}

/*
 * Before the program starts: Qt looks then whether somebody shows menu bars.
 * Whole messages up to the answer for the name are read here; what comes after
 * them is for the Mac.
 */
static void join_bus(const char *path)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	struct timeval soon = { 2, 0 }, never = { 0, 0 };
	char s[64], hex[32] = "";
	unsigned char h[16];
	uint32_t len, fields;

	snprintf(a.sun_path, sizeof(a.sun_path), "%.107s", path);
	snprintf(s, sizeof(s), "%u", getuid());
	for (char *c = s; *c; c++)
		sprintf(hex + strlen(hex), "%02x", *c);
	bus_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (bus_fd < 0)
		return;
	setsockopt(bus_fd, SOL_SOCKET, SO_RCVTIMEO, &soon, sizeof(soon));
	int n = snprintf(s + 1, sizeof(s) - 1, "AUTH EXTERNAL %s\r\n", hex) + 1;
	s[0] = 0;
	if (connect(bus_fd, (struct sockaddr *)&a, sizeof(a)) || write(bus_fd, s, (size_t)n) != n)
		goto no;
	for (n = 0; n < (int)sizeof(s) - 1; n++) {
		if (bus_take(s + n, 1))
			goto no;
		if (s[n] == '\n')
			break;
	}
	if (strncmp(s, "OK ", 3) || write(bus_fd, "BEGIN\r\n", 7) != 7 || bus_ask("Hello", NULL, 1) ||
	    bus_ask("RequestName", "com.canonical.AppMenu.Registrar", 2))
		goto no;
	for (int replies = 0; replies < 2; ) {
		char skip[512];
		if (bus_take(h, sizeof(h)))
			goto no;
		memcpy(&len, h + 4, 4);
		memcpy(&fields, h + 12, 4);
		size_t rest = ((size_t)fields + 7) / 8 * 8 + len;
		while (rest) {
			size_t k = rest < sizeof(skip) ? rest : sizeof(skip);
			if (bus_take(skip, k))
				goto no;
			rest -= k;
		}
		if (h[1] == 3)
			goto no;
		replies += h[1] == 2;
	}
	setsockopt(bus_fd, SOL_SOCKET, SO_RCVTIMEO, &never, sizeof(never));
	return;
no:
	close(bus_fd);
	bus_fd = -1;
}

/*
 * Links open on the Mac, unless the user has chosen a browser in Linux: a program
 * for them that is found before others, and a pipe to us.
 */
static int open_fd = -1;
static char open_dir[100];

static void put_file(const char *name, mode_t mode, const char *fmt, const char *arg)
{
	char path[160];

	snprintf(path, sizeof(path), "%s/%s", open_dir, name);
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
	if (fd < 0)
		return;
	dprintf(fd, fmt, arg);
	fchmod(fd, mode);
	close(fd);
}

static char **start_links(char **env)
{
	char path[160], *all;
	const char *was = "/usr/local/share:/usr/share", *run = NULL;

	for (char **v = env; *v; v++)
		if (!strncmp(*v, "XDG_DATA_DIRS=", 14) && (*v)[14])
			was = *v + 14;
		else if (logged_in && !strncmp(*v, "XDG_RUNTIME_DIR=/", 17))
			run = *v + 16;
	/* What the login's D-Bus starts outlives the window it was started
	 * for. So all windows of a login share the pipe: one of them hears. */
	snprintf(open_dir, sizeof(open_dir), "%s%s", run ? run : dir, run ? "/linoxs" : "");
	mkdir(open_dir, 0700);
	snprintf(path, sizeof(path), "%s/links", open_dir);
	if ((mkfifo(path, 0600) && errno != EEXIST) || (open_fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0)
		return env;
	snprintf(path, sizeof(path), "%s/share", open_dir);
	mkdir(path, 0700);
	snprintf(path, sizeof(path), "%s/share/applications", open_dir);
	mkdir(path, 0700);
	/* A pipe takes up to 4096 bytes in one piece */
	put_file("open-on-mac", 0700, "#!/bin/sh\n[ $# = 0 ] && set -- about:browser\n"
		 "for u; do\n\t[ ${#u} -le 4000 ] && printf '%%s\\n' \"$u\" >%s/links || exit 1\ndone\n", open_dir);
	put_file("share/applications/linoxs-open.desktop", 0600,
		 "[Desktop Entry]\nType=Application\nName=The Mac's browser\nComment=Opens links in the browser of the Mac\n"
		 "Exec=%s/open-on-mac %%u\nNoDisplay=true\nIcon=web-browser\n"
		 "MimeType=x-scheme-handler/http;x-scheme-handler/https;x-scheme-handler/mailto;\n", open_dir);
	put_file("share/applications/mimeinfo.cache", 0600, "[MIME Cache]\nx-scheme-handler/http=%1$s;\n"
		 "x-scheme-handler/https=%1$s;\nx-scheme-handler/mailto=%1$s;\n", "linoxs-open.desktop");
	if (asprintf(&all, "%s/share:%s", open_dir, was) > 0)
		env = with(env, "XDG_DATA_DIRS", all, 1);
	snprintf(path, sizeof(path), "%s/open-on-mac", open_dir);
	return with(env, "BROWSER", path, 0);
}

static void read_links(void)
{
	static char b[8192];
	static size_t n;
	ssize_t r = read(open_fd, b + n, sizeof(b) - n);

	if (r <= 0)
		return;
	n += (size_t)r;
	for (char *e; (e = memchr(b, '\n', n)); ) {
		frame(W_OPEN, 0, 0, b, (size_t)(e - b));
		n -= (size_t)(e + 1 - b);
		memmove(b, e + 1, n);
	}
	if (n == sizeof(b))
		n = 0;
}

/* What the shared bus or the user's systemd starts shall have a window too: in
 * the Mac's process of the latest program that has some. */
static void tell_bus(char **env)
{
	static const char prog[] = "/usr/bin/dbus-update-activation-environment";
	int st;
	pid_t pid = access(prog, X_OK) ? -1 : fork();

	if (!pid) {
		int null = open("/dev/null", O_RDWR);
		for (int i = 0; i < 3; i++)
			dup2(null, i);
		environ = env;
		execl(prog, prog, "--systemd", "WAYLAND_DISPLAY", "DISPLAY", "XDG_SESSION_TYPE", "GDK_BACKEND",
		      "QT_QPA_PLATFORM", "GSK_RENDERER", "LIBGL_ALWAYS_SOFTWARE", "GTK_MODULES", "NO_AT_BRIDGE",
		      "GTK_A11Y", "BROWSER", "XDG_DATA_DIRS", "VN_DEBUG", "VTEST_SOCKET_NAME", (char *)NULL);
		_exit(127);
	}
	if (pid > 0)
		waitpid(pid, &st, 0);
}

/* Is a process left that the program started, when it has ended itself? Some
 * put themselves in the background before they have a window (kate). */
static int others(void)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	int found = 0;

	while (d && !found && (e = readdir(d))) {
		char path[300], b[512], *p;
		int pid = atoi(e->d_name), up;
		if (pid <= 0 || pid == bus_pid || pid == x_pid)
			continue;
		snprintf(path, sizeof(path), "/proc/%d/stat", pid);
		FILE *f = fopen(path, "re");
		if (!f)
			continue;
		size_t n = fread(b, 1, sizeof(b) - 1, f);
		fclose(f);
		b[n] = 0;
		p = strrchr(b, ')');
		found = p && p[2] != 'Z' && sscanf(p + 3, "%d", &up) == 1 && up == getpid();
	}
	if (d)
		closedir(d);
	return found;
}

/* ---- X11 ---- */

static int x_socket(const struct sockaddr_un *a, socklen_t len)
{
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

	if (s >= 0 && (bind(s, (const struct sockaddr *)a, len) || listen(s, 128))) {
		close(s);
		s = -1;
	}
	return s;
}

/* Settings for programs with Xt's resources. The user's own come after ours.
 * Without a font that can be scaled xterm is tiny on a Retina screen. */
static void x_resources(char **env, char *path, size_t size)
{
	static const char *const own[] = { ".Xdefaults", ".Xresources" };
	const char *home = "";
	int scale = 1;
	char b[4096];
	FILE *f;

	snprintf(path, size, "%s/xresources", dir);
	if (!(f = fopen(path, "we")))
		return;
	for (char **v = env; *v; v++)
		if (!strncmp(*v, "J2D_UISCALE=", 12) && atoi(*v + 12) > 0)
			scale = atoi(*v + 12);	/* from linoxs gui */
	/* The satellite says this too, but maybe after the program asks */
	fprintf(f, "Xft.dpi: %d\n", 96 * scale);
	fputs("XTerm*faceName: Monospace\nXTerm*faceSize: 10\n"
	      "UXTerm*faceName: Monospace\nUXTerm*faceSize: 10\n", f);
	for (char **v = env; *v; v++)
		if (!strncmp(*v, "HOME=", 5))
			home = *v + 5;
	for (int i = 0; i < 2; i++) {
		size_t n;
		snprintf(b, sizeof(b), "%s/%s", home, own[i]);
		FILE *u = fopen(b, "re");
		while (u && (n = fread(b, 1, sizeof(b), u)))
			fwrite(b, 1, n, f);
		if (u)
			fclose(u);
		fputc('\n', f);
	}
	fclose(f);
}

/* X servers (also those of a nested desktop: labwc's Xwayland) want it
 * root's, as it is everywhere; one left by a user's X server is not. As root,
 * before a session with windows becomes its user. */
void x_dir_is_roots(void)
{
	struct stat xd;

	if (!lstat("/tmp/.X11-unix", &xd) && S_ISDIR(xd.st_mode) && xd.st_uid != 0 && !lchown("/tmp/.X11-unix", 0, 0))
		chmod("/tmp/.X11-unix", 01777);
}

/* LINOXS_WINDOW_SIZE of process PID, "WxH", or nothing */
/* LINOXS_WINDOW_SIZE and LINOXS_WINDOW_TITLE of the program, for its windows
 * (linoxs desktop: the compositor nested in one) */
static void wanted_size(pid_t pid, char *to, size_t n)
{
	char path[64], env[16384];
	unsigned w, h;

	snprintf(path, sizeof(path), "/proc/%d/environ", (int)pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t got = fd < 0 ? -1 : read(fd, env, sizeof(env) - 1);
	if (fd >= 0)
		close(fd);
	/* A program with file capabilities (kwin_wayland) is not ours to read:
	 * the variables of the one we started, then */
	if (got <= 0 && run_env) {
		got = 0;
		for (char **v = run_env; *v; v++)
			if (!strncmp(*v, "LINOXS_WINDOW_", 14) && got + (ssize_t)strlen(*v) + 1 < (ssize_t)sizeof(env)) {
				strcpy(env + got, *v);
				got += (ssize_t)strlen(*v) + 1;
			}
	}
	char size[32] = "", title[200] = "";
	for (ssize_t i = 0; i < got; i += (ssize_t)strlen(env + i) + 1) {
		env[got] = 0;
		if (!strncmp(env + i, "LINOXS_WINDOW_SIZE=", 19) &&
		    sscanf(env + i + 19, "%ux%u", &w, &h) == 2 && w >= 100 && h >= 100 && w <= 8192 && h <= 8192)
			snprintf(size, sizeof(size), "%ux%u", w, h);
		else if (!strncmp(env + i, "LINOXS_WINDOW_TITLE=", 20))
			snprintf(title, sizeof(title), "%s", env + i + 20);
	}
	/* "WxH", then a line with the title its windows shall have */
	title[strcspn(title, "\n")] = 0;
	snprintf(to, n, "%s%s%s", size, *title ? "\n" : "", title);
}

static char **start_x(char **env)
{
	char path[128];
	for (char **v = env; *v; v++)
		if (!strncmp(*v, "DISPLAY=", 8))
			return env;		/* the user has one */
	if (!in_path("Xwayland", env))
		return env;
	if (!mkdir("/tmp/.X11-unix", 01777))
		chmod("/tmp/.X11-unix", 01777);
	for (x_num = 0; x_num < 100; x_num++) {
		struct sockaddr_un a = { .sun_family = AF_UNIX };
		int n = snprintf(a.sun_path + 1, sizeof(a.sun_path) - 1, "/tmp/.X11-unix/X%d", x_num);
		/* This one goes with its process: free means that a file of
		 * the other kind is left over */
		x_fd[0] = x_socket(&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + (size_t)n));
		if (x_fd[0] < 0)
			continue;
		memmove(a.sun_path, a.sun_path + 1, (size_t)n + 1);
		unlink(a.sun_path);
		x_fd[1] = x_socket(&a, sizeof(a));
		if (x_fd[1] >= 0)
			break;
		close(x_fd[0]);
		x_fd[0] = -1;
	}
	if (x_fd[0] < 0)
		return env;
	x_is = X_WAITS;
	snprintf(path, sizeof(path), ":%d", x_num);
	env = with(env, "DISPLAY", path, 1);
	/* Wayland first, but these can do both */
	env = with(env, "GDK_BACKEND", "wayland,x11", 0);
	env = with(env, "QT_QPA_PLATFORM", "wayland;xcb", 0);
	env = with(env, "SDL_VIDEODRIVER", "wayland,x11", 0);
	/* Else Java waits for a frame around its windows, and does not hear
	 * of their new sizes */
	env = with(env, "_JAVA_AWT_WM_NONREPARENTING", "1", 0);
	x_resources(env, path, sizeof(path));
	return with(env, "XENVIRONMENT", path, 0);
}

static void x_stop(const char *why)
{
	fprintf(stderr, "linoxs: X11: %s\n", why);
	for (int i = 0; i < 2; i++) {
		close(x_fd[i]);
		x_fd[i] = -1;
	}
	x_pid = 0;
}

static uint64_t octal(const char *p, int n)
{
	uint64_t v = 0;

	for (; n-- && *p >= '0' && *p <= '7'; p++)
		v = v * 8 + (uint64_t)(*p - '0');
	return v;
}

/* All of x11.tar is here: plain files, without directories */
static void x_run(void)
{
	char at[80], path[256], lib[128], num[16], a[2][8];

	if (!x_len) {
		x_stop("build/guest/x11.tar is not there (tools/guest/x11.sh makes it)");
		return;
	}
	snprintf(at, sizeof(at), "%s/x11", dir);
	mkdir(at, 0700);
	for (size_t i = 0; i + 512 <= x_len && x_tar[i]; ) {
		const char *h = x_tar + i;
		uint64_t size = octal(h + 124, 12);
		i += 512;
		if (size > x_len - i || strnlen(h, 100) == 100 || *h == '.' || strchr(h, '/')) {
			x_stop("x11.tar is damaged");
			return;
		}
		snprintf(path, sizeof(path), "%s/%s", at, h);
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0700);
		int ok = fd >= 0 && write(fd, h + 512, size) == (ssize_t)size;
		if (fd >= 0)
			close(fd);
		if (!ok) {
			x_stop(strerror(errno));
			return;
		}
		i += (size + 511) / 512 * 512;
	}
	free(x_tar);
	x_tar = NULL;
	x_pid = fork();
	if (x_pid < 0) {
		x_stop(strerror(errno));
		return;
	}
	if (!x_pid) {
		int null = open("/dev/null", O_RDWR), in[2] = { dup(x_fd[0]), dup(x_fd[1]) };
		for (int i = 0; i < 1024; i++)	/* dup() has no FD_CLOEXEC */
			if (i > 2 && i != in[0] && i != in[1] && i != null)
				close(i);
		dup2(null, 0);
		dup2(null, 1);
		int log = 0;
		for (char **v = run_env; *v; v++)
			log |= !strncmp(*v, "LINOXS_X11_LOG=", 15);
		if (!log)
			dup2(null, 2);
		close(null);
		signal(SIGPIPE, SIG_DFL);	/* SIGINT stays ignored: it is for the program */
		signal(SIGCHLD, SIG_DFL);
		environ = run_env;
		unsetenv("LD_PRELOAD");		/* not for these libraries */
		unsetenv("LD_LIBRARY_PATH");
		snprintf(path, sizeof(path), "%s/ld.so", at);
		snprintf(lib, sizeof(lib), "%s/xwayland-satellite", at);
		snprintf(num, sizeof(num), ":%d", x_num);
		for (int i = 0; i < 2; i++)
			snprintf(a[i], sizeof(a[i]), "%d", in[i]);
		execl(path, path, "--inhibit-cache", "--library-path", at, lib, num, "-listenfd", a[0], "-listenfd", a[1], (char *)NULL);
		_exit(127);
	}
	x_is = X_RUNS;
	for (int i = 0; i < 2; i++) {
		close(x_fd[i]);
		x_fd[i] = -1;
	}
}

/* LINOXS_OPEN_WAIT=1, from a Mac app that was started to open files: the
 * program waits for the words to run, from the first W_RUN, which come
 * through this pipe. None, or none within 60 s: its own. */
static int open_wait = -1;

static void open_with(const char *p, size_t len)
{
	for (size_t at = 0; at < len;) {
		ssize_t r = write(open_wait, p + at, len - at);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		at += (size_t)r;
	}
	close(open_wait);
	open_wait = -1;
}

/* W_DROP: names for files from the Mac, in ~/Dropped, made empty (each 'f'
 * or 'd', then its name), so that nothing there is written over. Back: the
 * user and group, then the path of each, or an empty one */
static void drop_names(uint32_t id, const char *p, size_t len)
{
	static char b[65536];
	const char *home = NULL;
	char dirp[1024];
	size_t n = 0;

	for (char **v = run_env; v && *v; v++)
		if (!strncmp(*v, "HOME=", 5))
			home = *v + 5;
	snprintf(dirp, sizeof(dirp), "%s/Dropped", home && *home ? home : "/tmp");
	mkdir(dirp, 0755);
	n += (size_t)snprintf(b, sizeof(b), "%u:%u", (unsigned)getuid(), (unsigned)getgid()) + 1;
	for (size_t at = 0; at < len && n < sizeof(b) - 2048; at += strnlen(p + at, len - at) + 1) {
		const char *w = p + at;
		char path[2048] = "";
		if (strnlen(w, len - at) >= len - at || (*w != 'f' && *w != 'd') || !w[1] ||
		    strchr(w + 1, '/') || !strcmp(w + 1, ".") || !strcmp(w + 1, "..")) {
			b[n++] = 0;
			continue;
		}
		const char *name = w + 1, *dot = *w == 'f' ? strrchr(name, '.') : NULL;
		if (dot == name)
			dot = NULL;
		int stem = dot ? (int)(dot - name) : (int)strlen(name);
		for (int k = 1; k < 1000; k++) {
			if (k == 1)
				snprintf(path, sizeof(path), "%s/%s", dirp, name);
			else
				snprintf(path, sizeof(path), "%s/%.*s (%d)%s", dirp, stem, name, k, dot ? dot : "");
			int fd = *w == 'd' ? mkdir(path, 0755) : open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
			if (fd >= 0) {
				if (*w == 'f')
					close(fd);
				break;
			}
			*path = 0;
			if (errno != EEXIST)
				break;
		}
		n += (size_t)snprintf(b + n, sizeof(b) - n, "%s", path) + 1;
	}
	frame(W_DROP, id, 0, b, n);
}

static void handle(struct win_frame *f, char *p)
{
	struct client *c = client_of(f->type == W_DATA || f->type == W_GONE ? f->id : f->arg);
	struct thing *t = f->type == W_DATA || f->type == W_GONE ? NULL : find(f->id);

	switch (f->type) {
	case W_DATA: {
		if (!c || !f->len)
			return;
		struct out *o = calloc(1, sizeof(*o));
		if (!o || !(o->b = malloc(f->len)))
			leave(1);
		memcpy(o->b, p, f->len);
		o->len = f->len;
		memcpy(o->fd, c->held, sizeof(o->fd));
		o->nfd = c->nheld;
		c->nheld = 0;
		if (c->last)
			c->last->next = o;
		else
			c->first = o;
		c->last = o;
		c->waiting += f->len;
		if (c->waiting > MAX_WAIT || client_write(c))
			drop(c, 1);
		return;
	}
	case W_GONE:
		/* Without its GPU a program cannot go on, and Mesa would end
		 * it; but if it is reading, Mesa reads for ever. */
		if (c && c->gpu && c->pid > 1)
			kill(c->pid, SIGABRT);
		if (c)
			drop(c, 0);
		return;
	case W_AGAIN:
		if (t && t->kind == MEMORY && f->len == 8) {
			uint64_t size;
			memcpy(&size, p, 8);
			share(t, 0, size);
		}
		return;
	case W_CLOSE:
		if (f->id == W_GPU_IDS)
			for (struct thing *n, *i = things; i; i = n) {
				n = i->next;
				if (i->id > W_GPU_IDS)
					forget(i);
			}
		else if (t)
			forget(t);
		return;
	case W_ALLOC: {
		uint64_t size;
		if (t || f->len != 8)
			return;
		memcpy(&size, p, 8);
		int fd = memfd_create("linoxs-gpu", MFD_CLOEXEC);
		if (fd >= 0 && ftruncate(fd, (off_t)size))
			size = 0;
		share(thing(f->id, MEMORY, fd), 0, size);
		return;
	}
	case W_GIVE:
		if (t && c)
			hold(c, fcntl(t->fd, F_DUPFD_CLOEXEC, 3));
		return;
	case W_EVENT: {
		int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
		if (t || fd < 0)
			return;
		thing(f->id, EVENT, fd);
		hold(c, fcntl(fd, F_DUPFD_CLOEXEC, 3));
		return;
	}
	case W_SIGNAL:
		if (t && t->kind == EVENT) {
			eventfd_write(t->fd, 1);
			forget(t);
		}
		return;
	case W_WRITE:
		if (!t || t->kind != PIPE_OUT || t->last)
			return;
		if (f->len) {
			char *b = realloc(t->b, t->len + f->len);
			if (!b)
				leave(1);
			memcpy(b + t->len, p, f->len);
			t->b = b;
			t->len += f->len;
		} else {
			t->last = 1;
		}
		pipe_write(t);
		return;
	case W_FILE: {
		int fd = memfd_create("linoxs", MFD_CLOEXEC | MFD_ALLOW_SEALING);
		if (fd < 0)
			return;
		if (write(fd, p, f->len) != (ssize_t)f->len)
			say("a file for a window program is incomplete");
		lseek(fd, 0, SEEK_SET);
		fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE);
		hold(c, fd);
		return;
	}
	case W_NEW_PIPE: {
		int pp[2];
		if (pipe2(pp, O_CLOEXEC))
			return;
		fcntl(pp[0], F_SETFL, O_NONBLOCK);
		thing(f->id, PIPE_IN, pp[0]);
		hold(c, pp[1]);
		return;
	}
	case W_PASS:
		if (t) {
			int fd = fcntl(t->fd, F_DUPFD_CLOEXEC, 3);
			/* it was made not to block for our sake */
			fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
			hold(c, fd);
			forget(t);
		}
		return;
	case W_ICON: {
		char app[256];
		snprintf(app, sizeof(app), "%.*s", (int)f->len, p);
		send_icon(app);
		return;
	}
	case W_BUS:
		for (size_t at = 0; bus_fd >= 0 && at < f->len; ) {
			ssize_t r = write(bus_fd, p + at, f->len - at);
			if (r < 0 && errno == EINTR)
				continue;
			if (r <= 0)
				break;
			at += (size_t)r;
		}
		return;
	case W_RUN:
		if (open_wait >= 0)
			open_with(p, f->len);
		else
			run_action(f->id, p, f->len);
		return;
	case W_DROP:
		drop_names(f->id, p, f->len);
		return;
	case W_SPLIT:
		for (int h = 0; h < MAX_HELD; h++)
			if (held[h].fd > 0 && held[h].id == f->id)
				held[h].since = 0;	/* the Mac will not: keep it */
		return;
	case W_END:
		leave(0);
	case W_X11: {
		if (x_is != X_ASKED)
			return;
		if (!f->len) {
			x_run();
			return;
		}
		char *more = realloc(x_tar, x_len + f->len);
		if (!more)
			leave(1);
		x_tar = more;
		memcpy(x_tar + x_len, p, f->len);
		x_len += f->len;
		return;
	}
	}
}

/* ---- */

static char **with(char **env, const char *name, const char *value, int replace)
{
	size_t n = strlen(name);
	int k = 0;
	char *kv;

	for (; env[k]; k++)
		if (!strncmp(env[k], name, n) && env[k][n] == '=') {
			if (!replace)
				return env;
			break;
		}
	if (asprintf(&kv, "%s=%s", name, value) < 0)
		leave(1);
	if (env[k]) {
		env[k] = kv;
		return env;
	}
	char **e = calloc((size_t)k + 2, sizeof(*e));
	if (!e)
		leave(1);
	memcpy(e, env, (size_t)k * sizeof(*e));
	e[k] = kv;
	return e;
}

static volatile sig_atomic_t told;	/* to end: the signal */

static void on_signal(int sig)
{
	if (sig != SIGCHLD)
		told = sig;
}

/* The words of PID's command line, in B; NULL-ended in W */
static int cmdline(pid_t pid, char *b, size_t n, char **w, int max)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC), k = 0;
	ssize_t got = fd < 0 ? -1 : read(fd, b, n - 1);
	if (fd >= 0)
		close(fd);
	if (got <= 0)
		return -1;
	b[got] = 0;
	for (ssize_t i = 0; i < got && k < max; i += (ssize_t)strlen(b + i) + 1)
		w[k++] = b + i;
	w[k] = NULL;
	return (int)got;
}

/*
 * A program that has just connected: is it one of its own, for another Mac
 * app? If so, it is held here, unread, and the Mac asked (W_SPLIT). Not the
 * first, nor one of the program's own entry, nor one without an entry (a
 * helper of the program), nor in a desktop (LINOXS_SPLIT=0).
 */
static int split_off(int s, pid_t pid)
{
	static struct entry e;
	char b[4096], *w[33];
	int got;

	if (split_ok < 0) {
		/* A whole desktop: what starts in it is its own */
		split_ok = !(mine_is.n && !strcmp(mine_is.id, "linoxs-desktop"));
		for (char **v = run_env; v && *v; v++)
			if (!strcmp(*v, "LINOXS_SPLIT=0"))
				split_ok = 0;
	}
	if (pid <= 1 || pid == x_pid || pid == bus_pid)
		return 0;
	/* Another connection of a program that is held or handed over */
	for (int i = 0; i < MAX_HELD; i++)
		if (held[i].fd > 0 && held[i].pid == pid && held[i].nmore < MAX_MORE) {
			held[i].more[held[i].nmore++] = s;
			return 1;
		}
	for (int i = 0; i < MAX_HELD; i++)
		if (passed[i].c > 0 && passed[i].pid == pid) {
			if (send_fds(passed[i].c, pid, &s, 1)) {
				close(s);
				return 1;
			}
			close(passed[i].c);
			passed[i].c = 0;
		}
	if ((got = cmdline(pid, b, sizeof(b), w, 32)) < 0)
		return 0;
	char exe[64];
	snprintf(exe, sizeof(exe), "/proc/%d/exe", (int)pid);
	if (!realpath(exe, exe_known))
		*exe_known = 0;
	best_entry(w, &e);
	*exe_known = 0;
	int first = !*first_id;
	if (first)
		snprintf(first_id, sizeof(first_id), "%s", e.n ? e.id : mine_is.n ? mine_is.id : "-");
	int own = e.n && strcmp(e.id, first_id) && !(mine_is.n && !strcmp(e.id, mine_is.id));
	free_entry(&e);
	if (first || !own || !split_ok)
		return 0;
	struct held *h = NULL;
	for (int i = 0; i < MAX_HELD && !h; i++)
		if (held[i].fd <= 0)
			h = &held[i];
	if (!h)
		return 0;
	static uint32_t next = 1;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "/tmp/.linoxs-split-%d-%u-%ld", (int)getpid(), next, (long)random());
	int l = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (l < 0 || bind(l, (struct sockaddr *)&a, sizeof(a)) || listen(l, 1)) {
		if (l >= 0)
			close(l);
		return 0;
	}
	chmod(a.sun_path, 0777);	/* its relay may be another user's */
	*h = (struct held){ .fd = s, .lfd = l, .pid = pid, .id = next++, .since = time(NULL) };
	snprintf(h->path, sizeof(h->path), "%s", a.sun_path);
	/* PATH, then the words */
	char msg[4096 + 64];
	size_t n = (size_t)snprintf(msg, sizeof(msg), "%s", h->path) + 1;
	if ((size_t)got + n > sizeof(msg))
		got = (int)(sizeof(msg) - n);
	memcpy(msg + n, b, (size_t)got);
	frame(W_SPLIT, h->id, (uint32_t)pid, msg, n + (size_t)got);
	return 1;
}

/* PID, and FDS with it */
static int send_fds(int c, pid_t pid, const int *fds, int n)
{
	union { struct cmsghdr x; char b[CMSG_SPACE(sizeof(int) * (1 + MAX_MORE))]; } u = { 0 };
	uint32_t p = (uint32_t)pid;
	struct iovec v = { &p, sizeof(p) };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b,
			    .msg_controllen = CMSG_SPACE(sizeof(int) * (size_t)n) };
	struct cmsghdr *x = CMSG_FIRSTHDR(&m);
	x->cmsg_level = SOL_SOCKET;
	x->cmsg_type = SCM_RIGHTS;
	x->cmsg_len = CMSG_LEN(sizeof(int) * (size_t)n);
	memcpy(CMSG_DATA(x), fds, sizeof(int) * (size_t)n);
	return sendmsg(c, &m, MSG_NOSIGNAL) == sizeof(p);
}

/* What came with a pid: into FDS (at most MAX), their number; -1 at the end */
static int recv_fds(int c, pid_t *pid, int *fds, int max)
{
	union { struct cmsghdr x; char b[CMSG_SPACE(sizeof(int) * (1 + MAX_MORE))]; } u;
	uint32_t p = 0;
	struct iovec v = { &p, sizeof(p) };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof(u.b) };
	if (recvmsg(c, &m, MSG_CMSG_CLOEXEC) != sizeof(p))
		return -1;
	*pid = (pid_t)p;
	int n = 0;
	for (struct cmsghdr *x = CMSG_FIRSTHDR(&m); x; x = CMSG_NXTHDR(&m, x))
		if (x->cmsg_level == SOL_SOCKET && x->cmsg_type == SCM_RIGHTS)
			for (size_t k = 0; k < (x->cmsg_len - CMSG_LEN(0)) / sizeof(int); k++) {
				int fd;
				memcpy(&fd, CMSG_DATA(x) + k * sizeof(int), sizeof(int));
				if (n < max)
					fds[n++] = fd;
				else
					close(fd);
			}
	return n;
}

static int is_adopted(int fd)
{
	for (int i = 0; i < n_adopt; i++)
		if (adopt_fds[i] == fd)
			return 1;
	return 0;
}

static void held_gone(struct held *h)
{
	close(h->lfd);
	unlink(h->path);
	h->fd = h->lfd = 0;
}

/* The other relay asks for it: the connection, and its process */
static void hand_over(struct held *h)
{
	int c = accept4(h->lfd, NULL, NULL, SOCK_CLOEXEC);
	if (c < 0)
		return;
	int fds[1 + MAX_MORE] = { h->fd };
	memcpy(fds + 1, h->more, sizeof(int) * (size_t)h->nmore);
	if (!send_fds(c, h->pid, fds, 1 + h->nmore)) {
		close(c);
		return;
	}
	for (int i = 0; i <= h->nmore; i++)
		close(fds[i]);
	if (n_handed < (int)(sizeof(handed) / sizeof(*handed)))
		handed[n_handed++] = h->pid;
	struct passed *p = NULL;
	for (int i = 0; i < MAX_HELD && !p; i++)
		if (passed[i].c <= 0 || (kill(passed[i].pid, 0) && errno == ESRCH))
			p = &passed[i];
	if (p) {
		if (p->c > 0)
			close(p->c);
		*p = (struct passed){ .pid = h->pid, .c = c };
	} else {
		close(c);
	}
	h->nmore = 0;
	held_gone(h);
}

/* LINOXS_ADOPT=PATH: take on the connections that another relay holds; more
 * of them come the same way later */
static void adopt(char **env)
{
	const char *path = NULL;
	for (char **v = env; *v; v++)
		if (!strncmp(*v, "LINOXS_ADOPT=", 13))
			path = *v + 13;
	if (!path)
		return;
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	int c = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (c < 0 || connect(c, (struct sockaddr *)&a, sizeof(a)) ||
	    (n_adopt = recv_fds(c, &adopt_pid, adopt_fds, 1 + MAX_MORE)) <= 0) {
		fprintf(stderr, "linoxs: the program to show is not there any more\n");
		_exit(126);
	}
	for (int i = 0; i < n_adopt; i++)
		fcntl(adopt_fds[i], F_SETFL, fcntl(adopt_fds[i], F_GETFL) | O_NONBLOCK);
	fcntl(c, F_SETFL, fcntl(c, F_GETFL) | O_NONBLOCK);
	adopt_ctl = c;
}

static void serve(int listener, pid_t prog) __attribute__((noreturn));
static void serve(int listener, pid_t prog)
{
	/* Each piece of the GPU's memory takes two descriptors */
	struct rlimit many;
	if (!getrlimit(RLIMIT_NOFILE, &many)) {
		many.rlim_cur = many.rlim_max;
		setrlimit(RLIMIT_NOFILE, &many);
	}
	static char in[sizeof(struct win_frame) + WIN_MAX];
	size_t len = 0;
	int status = -1, n_clients = 0, had = 0, waits = 0, any = 0;
	uint32_t next_client = 1;
	struct sigaction sa = { .sa_handler = on_signal };

	sigaction(SIGCHLD, &sa, NULL);		/* so that poll returns */
	sigaction(SIGHUP, &sa, NULL);		/* linoxs has gone */
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	while (1) {
		struct pollfd pf[8 + MAX_CLIENTS + 64 + MAX_HELD];
		struct thing *at[64];
		int n = 2, nt = 0, st;
		pid_t p;

		if (told)
			leave(128 + told);
		/* Held too long, or the Mac will not: it stays here after all */
		for (int h = 0; h < MAX_HELD; h++)
			if (held[h].fd > 0 && (held[h].since == 0 || time(NULL) - held[h].since > 20)) {
				take_fds[0] = held[h].fd;
				memcpy(take_fds + 1, held[h].more, sizeof(int) * (size_t)held[h].nmore);
				n_take = 1 + held[h].nmore;
				take_pid = held[h].pid;
				held[h].nmore = 0;
				held_gone(&held[h]);
				for (int i = 0; i < n_take; i++)
					fcntl(take_fds[i], F_SETFL, fcntl(take_fds[i], F_GETFL) | O_NONBLOCK);
			}
		/* the connections we took on, then those kept after all */
		for (int q = 0; q < n_adopt + n_take; q++) {
			int k = q >= n_adopt;
			int fd = k ? take_fds[q - n_adopt] : adopt_fds[q];
			pid_t ap = k ? take_pid : adopt_pid;
			int i;
			for (i = 0; i < MAX_CLIENTS && clients[i].fd >= 0; i++)
				;
			if (i < MAX_CLIENTS) {
				clients[i] = (struct client){ .id = next_client++, .fd = fd, .pid = ap };
				n_clients++;
				had = any = 1;
				char want[256] = "";
				wanted_size(ap, want, sizeof(want));
				if (!*first_id)
					snprintf(first_id, sizeof(first_id), "%s", mine_is.n ? mine_is.id : "-");
				frame(W_CLIENT, clients[i].id, (uint32_t)ap, want, (uint32_t)strlen(want));
			} else {
				close(fd);
			}
		}
		n_adopt = n_take = 0;
		while ((p = waitpid(-1, &st, WNOHANG)) > 0)
			if (p == prog)
				status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
			else if (p == x_pid)
				x_stop("xwayland-satellite has ended");
		/* Some programs start another and end: their windows stay */
		if (status >= 0 && !n_clients && ((had && !x_pid) || status || waits++ > 100 || !others())) {
			if (status && status < 126 && !any && x_is == X_NONE)
				fprintf(stderr, "linoxs: it has opened no window. A program that knows only X11 needs "
					"Xwayland in the environment (the package xwayland)\n");
			leave(status);
		}

		pf[0] = (struct pollfd){ .fd = 0, .events = POLLIN };
		pf[1] = (struct pollfd){ .fd = listener, .events = POLLIN };
		for (int i = 0; i < MAX_CLIENTS; i++)
			pf[n++] = (struct pollfd){ .fd = clients[i].fd, .events = (short)(POLLIN | (clients[i].first ? POLLOUT : 0)) };
		for (struct thing *t = things; t && nt < 64; t = t->next)
			if (t->kind == PIPE_IN || (t->kind == PIPE_OUT && t->len)) {
				pf[n + nt] = (struct pollfd){ .fd = t->fd, .events = t->kind == PIPE_IN ? POLLIN : POLLOUT };
				at[nt++] = t;
			}
		int ib = n + nt;
		pf[ib] = (struct pollfd){ .fd = bus_fd, .events = POLLIN };
		pf[ib + 1] = (struct pollfd){ .fd = gpu_fd, .events = POLLIN };
		for (int i = 0; i < 2; i++)
			pf[ib + 2 + i] = (struct pollfd){ .fd = x_is == X_WAITS ? x_fd[i] : -1, .events = POLLIN };
		pf[ib + 4] = (struct pollfd){ .fd = open_fd, .events = POLLIN };
		for (int h = 0; h < MAX_HELD; h++)
			pf[ib + 5 + h] = (struct pollfd){ .fd = held[h].fd > 0 ? held[h].lfd : -1, .events = POLLIN };
		pf[ib + 5 + MAX_HELD] = (struct pollfd){ .fd = adopt_ctl, .events = POLLIN };
		/* a child may end between waitpid and here: look again soon */
		if (poll(pf, (nfds_t)(ib + 6 + MAX_HELD), status < 0 ? 1000 : 100) < 0)
			continue;
		if (pf[ib + 5 + MAX_HELD].revents) {
			/* another connection of the program we took on */
			pid_t ap;
			int got = recv_fds(adopt_ctl, &ap, adopt_fds, 1 + MAX_MORE);
			if (got < 0) {
				close(adopt_ctl);
				adopt_ctl = -1;
			} else {
				n_adopt = got;
				for (int i = 0; i < n_adopt; i++)
					fcntl(adopt_fds[i], F_SETFL, fcntl(adopt_fds[i], F_GETFL) | O_NONBLOCK);
			}
			continue;
		}
		for (int h = 0; h < MAX_HELD; h++)
			if (pf[ib + 5 + h].revents && held[h].fd > 0)
				hand_over(&held[h]);
		if (pf[ib + 4].revents)
			read_links();
		if (pf[ib + 2].revents || pf[ib + 3].revents) {
			x_is = X_ASKED;
			frame(W_X11, 0, 0, NULL, 0);
		}

		if (pf[ib].revents) {
			static char b[65536];
			ssize_t r = read(bus_fd, b, sizeof(b));
			if (r > 0) {
				frame(W_BUS, 0, 0, b, (size_t)r);
			} else if (!r || errno != EINTR) {
				close(bus_fd);
				bus_fd = -1;
			}
		}
		for (int i = 0; i < nt; i++) {
			struct thing *t = at[i];
			if (!pf[n + i].revents)
				continue;
			if (t->kind == PIPE_OUT) {
				pipe_write(t);
				continue;
			}
			static char b[65536];
			ssize_t r = read(t->fd, b, sizeof(b));
			if (r < 0 && (errno == EAGAIN || errno == EINTR))
				continue;
			frame(W_READ, t->id, 0, b, r > 0 ? (size_t)r : 0);
			if (r <= 0)
				forget(t);
		}
		for (int i = 0; i < MAX_CLIENTS; i++) {
			struct client *c = &clients[i];
			short re = pf[2 + i].revents;
			if (c->fd < 0 || !re)
				continue;
			if (((re & POLLOUT) && client_write(c)) || ((re & (POLLIN | POLLHUP | POLLERR)) && client_read(c))) {
				drop(c, 1);
				n_clients--;
			}
		}
		for (int gpu = 0; gpu < 2; gpu++) {
			if (!pf[gpu ? ib + 1 : 1].revents)
				continue;
			int s = accept4(gpu ? gpu_fd : listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK), i;
			for (i = 0; i < MAX_CLIENTS && clients[i].fd >= 0; i++)
				;
			if (s >= 0 && i == MAX_CLIENTS) {
				close(s);
			} else if (s >= 0) {
				struct ucred who = { 0 };
				socklen_t wl = sizeof(who);
				getsockopt(s, SOL_SOCKET, SO_PEERCRED, &who, &wl);
				if (!gpu && split_off(s, who.pid))
					continue;		/* held, for another Mac app */
				clients[i] = (struct client){ .id = next_client++, .fd = s, .gpu = gpu };
				n_clients++;
				had = 1;
				clients[i].pid = who.pid;
				any = 1;
				/* The first size it asks for: LINOXS_WINDOW_SIZE=WxH, as
				 * `linoxs desktop` gives a nested desktop, which takes
				 * the size it is given and has no other way to say */
				char want[256] = "";
				if (!gpu)
					wanted_size(who.pid, want, sizeof(want));
				frame(gpu ? W_GPU : W_CLIENT, clients[i].id, (uint32_t)who.pid, want, (uint32_t)strlen(want));
			}
		}
		if (pf[0].revents) {
			ssize_t r = read(0, in + len, sizeof(in) - len);
			if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN))
				leave(0);	/* the Mac's window program has gone */
			if (r > 0)
				len += (size_t)r;
			size_t done = 0;
			struct win_frame f;
			while (len - done >= sizeof(f)) {
				memcpy(&f, in + done, sizeof(f));
				if (f.len > WIN_MAX)
					leave(1);
				if (len - done < sizeof(f) + f.len)
					break;
				handle(&f, in + done + sizeof(f));
				done += sizeof(f) + f.len;
			}
			len -= done;
			memmove(in, in + done, len);
		}
		n_clients = 0;		/* without the satellite, which stays */
		for (int i = 0; i < MAX_CLIENTS; i++)
			n_clients += clients[i].fd >= 0 && !(x_pid && clients[i].pid == x_pid);
	}
}

static int has_module(void)
{
	static const char *const at[] = { "/usr/lib/aarch64-linux-gnu", "/usr/lib64", "/usr/lib" };
	char path[128];

	for (size_t i = 0; i < sizeof(at) / sizeof(*at); i++) {
		snprintf(path, sizeof(path), "%s/gtk-3.0/modules/libappmenu-gtk-module.so", at[i]);
		if (!access(path, R_OK))
			return 1;
	}
	return 0;
}

/* The environment's GTK 4.x, or -1. From 4.14 on it draws well with Vulkan. */
static int gtk4_minor(void)
{
	static const char *const at[] = { "/usr/lib/*/libgtk-4.so.1.*", "/usr/lib/libgtk-4.so.1.*", "/usr/lib64/libgtk-4.so.1.*" };
	int minor = -1;

	for (int i = 0; i < 3 && minor < 0; i++) {
		glob_t g = { 0 };
		if (!glob(at[i], 0, NULL, &g))	/* 4.18.6 is libgtk-4.so.1.1800.6 */
			minor = atoi(strstr(g.gl_pathv[0], ".so.1.") + 6) / 100;
		globfree(&g);
	}
	return minor;
}

/* Wanted with LINOXS_OPENGL=gpu, and not by itself: on the Mac's GPU there is
 * OpenGL 2.1 and ES 2.0 only, as its driver has no transform feedback, while
 * the CPU has all versions (decision 0014). */
static int gl_on_gpu(char **env)
{
	for (; *env; env++)
		if (!strcmp(*env, "LINOXS_OPENGL=gpu"))
			return 1;
	return 0;
}

/* Does the environment have Mesa's driver Venus? */
static int has_venus(void)
{
	static const char *const at[] = { "/usr/share/vulkan/icd.d/virtio_icd*.json", "/etc/vulkan/icd.d/virtio_icd*.json" };
	int have = 0;

	for (int i = 0; i < 2 && !have; i++) {
		glob_t g = { 0 };
		have = !glob(at[i], 0, NULL, &g);
		globfree(&g);
	}
	return have;
}

int serve_windows, serve_gpu;	/* sessions.c: this program is for `linoxs gui` */

/*
 * Make the socket and start serving it. Returns in a new process, which is to
 * become the program ARGV, with the environment for it. BUS: with a D-Bus.
 */
static char **wait_for_words(int fd, char **argv)
{
	static char b[65536];
	static char *words[256];
	struct pollfd p = { fd, POLLIN, 0 };
	size_t n = 0;
	int k = 0;

	while (n < sizeof(b) - 1) {
		int r = poll(&p, 1, n ? 5000 : 60000);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		ssize_t got = read(fd, b + n, sizeof(b) - 1 - n);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		n += (size_t)got;
	}
	close(fd);
	if (!n || b[n - 1])
		return argv;
	for (size_t at = 0; at < n && k < 255; at += strlen(b + at) + 1)
		words[k++] = b + at;
	words[k] = NULL;
	return words;
}

char **start_windows(char **env, char ***argvp, int bus)
{
	char **argv = *argvp;
	int waits[2] = { -1, -1 };
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	static const char *const defaults[][2] = {
		/* Toolkits that would look for X first, or for a GPU */
		{ "GDK_BACKEND", "wayland" }, { "QT_QPA_PLATFORM", "wayland" },
		{ "SDL_VIDEODRIVER", "wayland" }, { "MOZ_ENABLE_WAYLAND", "1" },
		{ "ELECTRON_OZONE_PLATFORM_HINT", "wayland" },
		{ "GSK_RENDERER", "cairo" }, { "LIBGL_ALWAYS_SOFTWARE", "1" },
		/* Not there by itself: the package appmenu-gtk3-module. With it
		 * most GTK 3 programs have their menus in the Mac's menu bar. */
		{ "GTK_MODULES", "appmenu-gtk-module" },
		/* there is no accessibility bus to wait for */
		{ "NO_AT_BRIDGE", "1" }, { "GTK_A11Y", "none" },
	};
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

	strcpy(dir, "/tmp/linoxs-gui.XXXXXX");
	if (s < 0 || !mkdtemp(dir)) {
		fprintf(stderr, "linoxs: %s: %s\n", dir, strerror(errno));
		_exit(126);
	}
	/* Its lock, as libwayland's: else a compositor started inside (a
	 * nested desktop's) takes the socket's name as a stale one's */
	char lock[160];
	snprintf(lock, sizeof(lock), "%s/wayland-0.lock", dir);
	lock_fd = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
	if (lock_fd >= 0)
		flock(lock_fd, LOCK_EX | LOCK_NB);
	snprintf(a.sun_path, sizeof(a.sun_path), "%s/wayland-0", dir);
	if (bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 16)) {
		fprintf(stderr, "linoxs: %s: %s\n", a.sun_path, strerror(errno));
		_exit(126);
	}
	for (int i = 0; i < MAX_CLIENTS; i++)
		clients[i].fd = -1;
	if (serve_gpu) {
		/* Mesa's Vulkan driver for virtual machines, Venus, over the
		 * socket that it has for tests (decision 0014) */
		gpu_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
		snprintf(a.sun_path, sizeof(a.sun_path), "%s/gpu-0", dir);
		if (gpu_fd < 0 || bind(gpu_fd, (struct sockaddr *)&a, sizeof(a)) || listen(gpu_fd, 16)) {
			fprintf(stderr, "linoxs: %s: %s\n", a.sun_path, strerror(errno));
			_exit(126);
		}
		env = with(env, "VN_DEBUG", "vtest", 0);
		env = with(env, "VTEST_SOCKET_NAME", a.sun_path, 1);
		/* A third of the CPU time that GTK 4 takes with cairo */
		if (has_venus() && gtk4_minor() >= 14)
			env = with(env, "GSK_RENDERER", "vulkan", 0);
		if (gl_on_gpu(env) && has_venus()) {
			/* OpenGL through Vulkan. With LIBGL_ALWAYS_SOFTWARE,
			 * as otherwise Mesa wants a /dev/dri: linoxs-gpu tells
			 * Zink that it is a CPU (gpu/vulkan.c), and the real
			 * one, llvmpipe, must not be found before it. */
			env = with(env, "LIBGL_ALWAYS_SOFTWARE", "1", 1);
			env = with(env, "MESA_LOADER_DRIVER_OVERRIDE", "zink", 0);
			env = with(env, "VK_LOADER_DRIVERS_DISABLE", "*lvp*", 0);
			env = with(env, "ZINK_INLINE_UNIFORMS", "0", 0);
		}

	}
	if (logged_in) {	/* that directory is the login's, for all of them */
		snprintf(a.sun_path, sizeof(a.sun_path), "%s/wayland-0", dir);
		env = with(env, "WAYLAND_DISPLAY", a.sun_path, 1);
	} else {
		env = with(env, "XDG_RUNTIME_DIR", dir, 1);
		env = with(env, "WAYLAND_DISPLAY", "wayland-0", 1);
	}
	env = with(env, "XDG_SESSION_TYPE", "wayland", 1);
	env = start_x(env);
	for (size_t i = 0; i < sizeof(defaults) / sizeof(*defaults); i++)
		if (strcmp(defaults[i][0], "GTK_MODULES") || has_module())
			env = with(env, defaults[i][0], defaults[i][1], 0);
	env = start_links(env);
	find_mine(env);
	if (bus)
		env = start_bus(env);
	if (logged_in)
		tell_bus(env);
	for (int i = 0; env[i]; i++)
		if (!strcmp(env[i], "LINOXS_OPEN_WAIT=1")) {
			for (int k = i; env[k]; k++)
				env[k] = env[k + 1];
			if (pipe2(waits, O_CLOEXEC))
				waits[0] = waits[1] = -1;
			break;
		}
	run_env = env;
	find_entry(argv);
	adopt(env);
	pid_t pid = fork();
	if (pid < 0)
		_exit(126);
	if (!pid && adopt_pid > 0) {
		/* Our program is the one whose windows we took on: we only
		 * wait for its end, as for a program we started */
		for (int i = 0; i < n_adopt; i++)
			close(adopt_fds[i]);
		close(adopt_ctl);
		while (!kill(adopt_pid, 0) || errno == EPERM)
			sleep(1);
		_exit(0);
	}
	if (pid) {
		/* What exec would close: above all the other end of our own
		 * standard input, whose end tells us that the Mac has gone. */
		if (waits[0] >= 0)
			close(waits[0]);
		open_wait = waits[1];
		for (int i = 3; i < 1024; i++)
			if (i != s && i != open_wait && i != bus_fd && i != gpu_fd && i != open_fd && i != x_fd[0] && i != x_fd[1] && i != lock_fd && i != adopt_ctl && !is_adopted(i))
				close(i);
		prctl(PR_SET_CHILD_SUBREAPER, 1);
		send_entry();
		if (bus_fd >= 0)
			frame(W_BUS, 0, 0, NULL, 0);
		serve(s, pid);
	}
	if (waits[0] >= 0) {
		close(waits[1]);
		*argvp = wait_for_words(waits[0], argv);
	}
	as_program();
	return env;
}

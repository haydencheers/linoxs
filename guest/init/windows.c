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
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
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
	int fd;
	struct out *first, *last;
	size_t waiting;
	int held[MAX_FDS], nheld;	/* for its next W_DATA */
} clients[MAX_CLIENTS];

enum kind { MEMORY, PIPE_OUT, PIPE_IN };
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

static void leave(int status) __attribute__((noreturn));
static void leave(int status)
{
	struct timespec tick = { 0, 20000000 };

	signal(SIGTERM, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	kill(0, SIGTERM);		/* our session: the program and what it started */
	for (int i = 0; i < 50; i++) {
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
		if (waitpid(-1, NULL, WNOHANG) < 0)
			break;
		nanosleep(&tick, NULL);
	}
	/* Sockets and the like, as a login's: gone with it. Not into a file
	 * system that something has mounted there (gvfs does). */
	nftw(dir, remove_one, 16, FTW_DEPTH | FTW_PHYS | FTW_MOUNT);
	_exit(status);
}

/* ---- descriptors ---- */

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

static void send_icon(const char *app)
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
	const char *home = getenv("HOME");
	char mine[512], path[1024], name[512], icon[512] = "";
	const char *dirs[] = { mine, "/usr/local/share", "/usr/share", "/var/lib/flatpak/exports/share" };
	size_t nd = sizeof(dirs) / sizeof(*dirs);

	snprintf(mine, sizeof(mine), "%s/.local/share", home ? home : "");
	if (!*app || strchr(app, '/'))
		goto none;
	for (size_t d = 0; d < nd && !*icon; d++) {
		snprintf(path, sizeof(path), "%s/applications", dirs[d]);
		DIR *dir = opendir(path);
		struct dirent *e;
		while (dir && (e = readdir(dir)))
			if (desktop_is(path, e->d_name, app, icon, sizeof(icon)))
				break;
		if (dir)
			closedir(dir);
	}
	if (*icon == '/') {
		icon_file(icon);
		return;
	}
	snprintf(name, sizeof(name), "%s", *icon ? icon : app);
	if (strchr(name, '/'))
		goto none;
	for (size_t i = 0; i < sizeof(places) / sizeof(*places); i++)
		for (size_t d = 0; d < nd; d++) {
			char rest[768];
			snprintf(rest, sizeof(rest), places[i], name);
			snprintf(path, sizeof(path), "%s/%s", dirs[d], rest);
			if (!access(path, R_OK)) {
				icon_file(path);
				return;
			}
		}
none:
	frame(W_ICON, 0, 0, NULL, 0);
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
		if (t)
			forget(t);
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
	case W_END:
		leave(0);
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

static void serve(int listener, pid_t prog) __attribute__((noreturn));
static void serve(int listener, pid_t prog)
{
	static char in[sizeof(struct win_frame) + WIN_MAX];
	size_t len = 0;
	int status = -1, n_clients = 0;
	uint32_t next_client = 1;
	struct sigaction sa = { .sa_handler = on_signal };

	sigaction(SIGCHLD, &sa, NULL);		/* so that poll returns */
	sigaction(SIGHUP, &sa, NULL);		/* linoxs has gone */
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	while (1) {
		struct pollfd pf[2 + MAX_CLIENTS + 64];
		struct thing *at[64];
		int n = 2, nt = 0, st;
		pid_t p;

		if (told)
			leave(128 + told);
		while ((p = waitpid(-1, &st, WNOHANG)) > 0)
			if (p == prog)
				status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
		/* Some programs start another and end: their windows stay */
		if (status >= 0 && !n_clients)
			leave(status);

		pf[0] = (struct pollfd){ .fd = 0, .events = POLLIN };
		pf[1] = (struct pollfd){ .fd = listener, .events = POLLIN };
		for (int i = 0; i < MAX_CLIENTS; i++)
			pf[n++] = (struct pollfd){ .fd = clients[i].fd, .events = (short)(POLLIN | (clients[i].first ? POLLOUT : 0)) };
		for (struct thing *t = things; t && nt < 64; t = t->next)
			if (t->kind == PIPE_IN || (t->kind == PIPE_OUT && t->len)) {
				pf[n + nt] = (struct pollfd){ .fd = t->fd, .events = t->kind == PIPE_IN ? POLLIN : POLLOUT };
				at[nt++] = t;
			}
		/* a child may end between waitpid and here: look again soon */
		if (poll(pf, (nfds_t)(n + nt), status < 0 ? 1000 : 100) < 0)
			continue;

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
		if (pf[1].revents) {
			int s = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK), i;
			for (i = 0; i < MAX_CLIENTS && clients[i].fd >= 0; i++)
				;
			if (s >= 0 && i == MAX_CLIENTS) {
				close(s);
			} else if (s >= 0) {
				clients[i] = (struct client){ .id = next_client++, .fd = s };
				n_clients++;
				frame(W_CLIENT, clients[i].id, 0, NULL, 0);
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
		n_clients = 0;
		for (int i = 0; i < MAX_CLIENTS; i++)
			n_clients += clients[i].fd >= 0;
	}
}

int serve_windows;	/* sessions.c: this program is for `linoxs gui` */

/*
 * Make the socket and start serving it. Returns in a new process, which is to
 * become the program, with the environment for it.
 */
char **start_windows(char **env)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	static const char *const defaults[][2] = {
		/* Toolkits that would look for X first, or for a GPU */
		{ "GDK_BACKEND", "wayland" }, { "QT_QPA_PLATFORM", "wayland" },
		{ "SDL_VIDEODRIVER", "wayland" }, { "MOZ_ENABLE_WAYLAND", "1" },
		{ "ELECTRON_OZONE_PLATFORM_HINT", "wayland" },
		{ "GSK_RENDERER", "cairo" }, { "LIBGL_ALWAYS_SOFTWARE", "1" },
		/* there is no accessibility bus to wait for */
		{ "NO_AT_BRIDGE", "1" }, { "GTK_A11Y", "none" },
	};
	int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

	strcpy(dir, "/tmp/linoxs-gui.XXXXXX");
	if (s < 0 || !mkdtemp(dir)) {
		fprintf(stderr, "linoxs: %s: %s\n", dir, strerror(errno));
		_exit(126);
	}
	snprintf(a.sun_path, sizeof(a.sun_path), "%s/wayland-0", dir);
	if (bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 16)) {
		fprintf(stderr, "linoxs: %s: %s\n", a.sun_path, strerror(errno));
		_exit(126);
	}
	for (int i = 0; i < MAX_CLIENTS; i++)
		clients[i].fd = -1;
	pid_t pid = fork();
	if (pid < 0)
		_exit(126);
	if (pid) {
		/* What exec would close: above all the other end of our own
		 * standard input, whose end tells us that the Mac has gone. */
		for (int i = 3; i < 1024; i++)
			if (i != s)
				close(i);
		serve(s, pid);
	}
	/* Its output is for the terminal; ours is the channel */
	int null = open("/dev/null", O_RDONLY);
	dup2(null, 0);
	dup2(2, 1);
	env = with(env, "XDG_RUNTIME_DIR", dir, 1);
	env = with(env, "WAYLAND_DISPLAY", "wayland-0", 1);
	env = with(env, "XDG_SESSION_TYPE", "wayland", 1);
	for (size_t i = 0; i < sizeof(defaults) / sizeof(*defaults); i++)
		env = with(env, defaults[i][0], defaults[i][1], 0);
	return env;
}

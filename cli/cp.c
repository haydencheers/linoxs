// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs cp, as docker cp, and linoxs top. The Mac's tar works on this side
 * and init itself on the other (guest/init/own.c), so that a container needs
 * no tools. What is stopped is started for it, without its main program,
 * ports or network, and stopped again.
 */
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <dirent.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "env.h"

/* Run one of init's own programs in NAME. START: also if it is stopped */
int own_run(const char *name, int argc, char **argv, int input, int start)
{
	struct opts o = { 0 }, as = { .user = "0", .workdir = "/" };
	struct buf req = { 0 };
	int started, wait = -1;

	if (start && !is_up(name)) {
		saved_options(name, &o);
		if (is_container(name)) {
			o.only_own = 1;
			o.no_net = 1;
			o.ports.n = 0;
		}
		wait = watch_end(name);
	}
	build_request(name, &as, 0, argc, argv, &req);
	int s = reach(name, start ? &o : NULL, &started);
	if (s < 0)
		fail("container %s is not running", name);
	int status = attend(s, &req, S_OPEN, SES_OWN, input);
	close(s);
	if (started && !o.only_own) {
		if (wait >= 0)
			close(wait);	/* an environment: others may use it by now */
	} else if (started) {
		wait_end(wait);		/* on its disk, and free to be started */
	}
	return status;
}

/* "NAME:PATH": the path, and *NAME; or NULL: on the Mac, as docker splits it */
static const char *split(const char *arg, const char **name)
{
	const char *c = strchr(arg, ':');

	*name = NULL;
	if (!c || c == arg || *arg == '/' || *arg == '.')
		return NULL;
	*name = strndup(arg, (size_t)(c - arg));
	return c + 1;
}

/* Ends in "/" or "/.", or is ".": the directory, not a link to it */
static int dir_meant(const char *p)
{
	size_t n = strlen(p);

	return (n && p[n - 1] == '/') || !strcmp(p, ".") || (n > 1 && !strcmp(p + n - 2, "/."));
}

/* "x/." or ".": only what is in it */
static int inside_meant(const char *p)
{
	size_t n = strlen(p);

	return !strcmp(p, ".") || (n > 1 && !strcmp(p + n - 2, "/."));
}

static char *base_of(const char *p)
{
	char *b = basename(strdup(p));

	return strdup(!strcmp(b, "/") || !strcmp(b, "..") ? "." : b);
}

static pid_t tar_pid;

static void tar(int in, int out, const char *const *v)
{
	fflush(NULL);
	tar_pid = fork();
	if (tar_pid < 0)
		fail("fork: %s", strerror(errno));
	if (tar_pid)
		return;
	char c;
	/* The end comes when nobody has the other side, us included. */
	if (in >= 0)
		for (int fd = 3; fd < 64; fd++)
			if (fd != in)
				close(fd);
	/* Nothing comes if the other side refuses, and has said why. */
	if (in >= 0 && recv(in, &c, 1, MSG_PEEK) <= 0)
		_exit(0);
	if (in >= 0)
		dup2(in, 0);
	if (out >= 0)
		dup2(out, 1);
	signal(SIGINT, SIG_DFL);
	signal(SIGPIPE, SIG_DFL);
	setenv("COPYFILE_DISABLE", "1", 1);	/* no ._ files */
	setenv("LC_ALL", "en_US.UTF-8", 1);
	execv("/usr/bin/tar", (char *const *)v);
	fprintf(stderr, "linoxs: /usr/bin/tar: %s\n", strerror(errno));
	_exit(1);
}

static int tar_status(void)
{
	int st;

	while (waitpid(tar_pid, &st, 0) < 0)
		if (errno != EINTR)
			return 1;
	return st == 0 || (WIFSIGNALED(st) && WTERMSIG(st) == SIGPIPE) ? 0 : 1;
}

/* tar's patterns: NAME itself */
static const char *literal(const char *name)
{
	struct buf b = { 0 };

	puts_(&b, "");
	for (; *name; name++) {
		if (strchr("*?[]\\", *name))
			puts_(&b, "\\");
		put(&b, name, 1);
	}
	return b.s;
}

static int copy_from(const char *name, const char *src, const char *dst, int follow)
{
	const char *root, *dir = NULL, *kind = "-";
	struct stat st;
	int sv[2], status;

	if (!strcmp(dst, "-")) {
		if (isatty(1))
			fail("cp would write a tar file to your terminal; send it to a file or a program");
		char *v[] = { "cp-out", (char *)src, base_of(src), "-", follow ? "1" : "0" };
		return own_run(name, 5, v, 0, 1);
	}
	if (!stat(dst, &st) && S_ISDIR(st.st_mode)) {
		root = inside_meant(src) ? "." : base_of(src);
		dir = dst;
		struct stat old;
		if (strcmp(root, ".") && !lstat(xasprintf("%s/%s", dst, root), &old))
			kind = S_ISDIR(old.st_mode) ? "d" : "f";
	} else {
		char *real = realpath(dst, NULL);	/* through a link, as docker */
		if (real)
			kind = "f";
		else if (dir_meant(dst))
			kind = "d";
		root = base_of(real ? real : dst);
		dir = strdup(dirname(strdup(real ? real : dst)));
		if (stat(dir, &st) || !S_ISDIR(st.st_mode))
			fail("no such directory: %s", dir);
	}
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv))
		fail("socketpair: %s", strerror(errno));
	fcntl(sv[0], F_SETFD, FD_CLOEXEC);
	fcntl(sv[1], F_SETFD, FD_CLOEXEC);
	/* Only ROOT, whatever the other side sends; and nothing beside DIR,
	 * which tar sees to by itself. */
	const char *v[] = { "tar", "-xpf", "-", "--no-same-owner", "--no-xattrs", "--no-acls", "--no-fflags",
			    "--no-mac-metadata", "-C", dir, "--", literal(root), NULL };
	if (!strcmp(root, "."))
		v[10] = NULL;
	tar(sv[0], -1, v);
	close(sv[0]);
	dup2(sv[1], 1);
	close(sv[1]);
	signal(SIGPIPE, SIG_IGN);
	char *a[] = { "cp-out", (char *)src, (char *)root, (char *)kind, follow ? "1" : "0" };
	status = own_run(name, 5, a, 0, 1);
	int null = open("/dev/null", O_WRONLY);
	dup2(null, 1);		/* the end, for tar */
	int bad = tar_status();
	return status ? status : bad;
}

static int copy_to(const char *src, const char *name, const char *dst, int follow, int owners)
{
	const char *v[16] = { "tar", "--no-xattrs", "--no-acls", "--no-fflags", "--no-mac-metadata",
			      "--no-read-sparse", "-cf", "-" };
	const char *kind = "t", *base = "";
	struct stat st;
	int n = 8, p[2];

	if (!strcmp(src, "-")) {
		if (isatty(0))
			fail("cp - reads a tar file from standard input, which is your terminal");
		v[n++] = "@-";		/* of any kind that the Mac's tar knows */
	} else {
		const char *real = src;
		if (follow || dir_meant(src) ? stat(src, &st) : lstat(src, &st))
			fail("%s: %s", src, strerror(errno));
		if (dir_meant(src) && !S_ISDIR(st.st_mode))
			fail("%s: %s", src, strerror(ENOTDIR));
		if ((follow || S_ISDIR(st.st_mode)) && !(real = realpath(src, NULL)))
			fail("%s: %s", src, strerror(errno));
		if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode) && !S_ISFIFO(st.st_mode))
			fail("%s: not a file or directory", src);
		kind = S_ISDIR(st.st_mode) ? "d" : "f";
		if (!inside_meant(src)) {
			base = base_of(src);
			if (!strcmp(base, "."))		/* "..", "/" */
				base = !strcmp(real, "/") ? "" : base_of(real);
		}
		/* LINOXS_CP_OWNER=UID:GID, from linoxs-window for files dropped
		 * on a window: theirs, whose window it is */
		const char *who = getenv("LINOXS_CP_OWNER");
		unsigned uid, gid;
		if (!owners && who && sscanf(who, "%u:%u", &uid, &gid) == 2) {
			v[n++] = xasprintf("--uid=%u", uid);
			v[n++] = xasprintf("--gid=%u", gid);
		} else if (!owners) {
			v[n++] = "--uid=0";
			v[n++] = "--gid=0";
		}
		v[n++] = "-C";
		v[n++] = *kind == 'd' ? real : strdup(dirname(strdup(real)));
		v[n++] = *kind == 'd' ? "." : xasprintf("./%s", base_of(real));
	}
	v[n] = NULL;
	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	tar(-1, p[1], v);
	close(p[1]);
	dup2(p[0], 0);
	close(p[0]);
	char *a[] = { "cp-in", (char *)dst, (char *)kind, (char *)base };
	int status = own_run(name, 4, a, 1, 1);
	int null = open("/dev/null", O_RDONLY);
	dup2(null, 0);		/* lets tar end if the other side refused */
	int bad = tar_status();
	return status ? status : bad;
}

int container_cp(int argc, char **argv)
{
	int follow = 0, owners = 0, quiet = 0;
	const struct word_opt t[] = { { "follow-link", 'L', &follow, 0, 0 }, { "archive", 'a', &owners, 0, 0 },
		{ "quiet", 'q', &quiet, 0, 0 }, { 0 } };
	const char *use = "cp [-L] [-a] NAME:PATH PATH|- | PATH|- NAME:PATH", *from, *to;
	struct list w = word_options(argc, argv, t, use);

	if (w.n != 2)
		fail("usage: linoxs %s", use);
	const char *src = split(w.v[0], &from), *dst = split(w.v[1], &to);
	if (from && to)
		fail("cp: one of the two has to be on the Mac");
	if (!from && !to)
		fail("cp: one of the two has to be NAME:PATH, in a container or environment");
	if (from)
		return copy_from(must_find(from), *src ? src : "/", w.v[1], follow);
	return copy_to(w.v[0], must_find(to), *dst ? dst : "/", follow, owners);
}

int container_export(int argc, char **argv)
{
	const char *to = NULL, *part = NULL;
	const struct word_opt t[] = { { "output", 'o', 0, &to, 0 }, { 0 } };
	struct list w = word_options(argc, argv, t, "export [-o FILE] NAME");
	struct stat st;

	if (w.n != 1)
		fail("usage: linoxs export [-o FILE] NAME");
	const char *name = must_find(w.v[0]);
	if (!to && isatty(1))
		fail("export would write a tar file to your terminal; use -o FILE, or send it to a program");
	if (to && !stat(to, &st) && !S_ISREG(st.st_mode))
		fail("%s: is there, and not a file", to);
	if (to) {			/* not half of it under its name */
		part = xasprintf("%s.%d.part", to, (int)getpid());
		int fd = open(part, O_WRONLY | O_CREAT | O_EXCL, 0600);
		if (fd < 0)
			fail("%s: %s", to, strerror(errno));
		dup2(fd, 1);
		close(fd);
	}
	char *v[] = { "export" };
	int status = own_run(name, 1, v, 0, 1);
	if (part && !status && rename(part, to)) {
		fprintf(stderr, "linoxs: %s: %s\n", to, strerror(errno));
		status = 1;
	}
	if (part && status)
		unlink(part);
	return status;
}

int container_top(int argc, char **argv)
{
	time_t now = time(NULL);

	if (argc < 1 || *argv[0] == '-')
		fail("usage: linoxs top NAME");
	if (argc > 1 && (argc > 2 || strcmp(argv[1], "-ef")))
		fail("top shows what ps -ef does; for other options of ps: linoxs exec %s ps ...", argv[0]);
	char *v[] = { "top", xasprintf("%ld", localtime(&now)->tm_gmtoff) };
	return own_run(must_find(argv[0]), 2, v, 0, 0);
}

/* The layers of the image whose configuration is HEX, from the image or a
 * name that stands for it; NULL if it is no longer here */
static struct list image_layers(const char *hex)
{
	struct list l = { 0 };
	char line[200];
	FILE *f = fopen(xasprintf("%s/images/%s/layers", home(), hex), "r");
	DIR *d;
	struct dirent *e;

	if (!f && (d = opendir(xasprintf("%s/refs", home())))) {
		while (!f && (e = readdir(d))) {
			FILE *r = *e->d_name == '.' ? NULL : fopen(xasprintf("%s/refs/%s", home(), e->d_name), "r");
			if (r && fgets(line, sizeof(line), r) && !strncmp(line, "sha256:", 7) &&
			    !strncmp(line + 7, hex, strlen(hex)) && line[7 + strlen(hex)] == '\n')
				f = r;
			else if (r)
				fclose(r);
		}
		closedir(d);
	}
	if (!f)
		return l;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		const char *h = strncmp(line, "sha256:", 7) ? line : line + 7;
		if (*h)
			add(&l, xasprintf("%s/blobs/sha256/%s", home(), h));
	}
	fclose(f);
	return l;
}

int container_diff(int argc, char **argv)
{
	struct list w = word_options(argc, argv, (const struct word_opt[]){ { 0 } }, "diff NAME");

	if (w.n != 1)
		fail("usage: linoxs diff NAME");
	const char *name = must_find(w.v[0]);
	const char *img = file_of(name, "image");
	FILE *f = fopen(img, "r");
	char line[300], hex[300] = "";
	if (!f || !fgets(line, sizeof(line), f) || !fgets(hex, sizeof(hex), f))
		fail("%s: made without an image, so there is nothing to compare with", name);
	fclose(f);
	hex[strcspn(hex, "\n")] = 0;
	struct list layers = image_layers(hex);
	for (int i = 0; i < layers.n; i++)
		if (access(layers.v[i], R_OK))
			layers.n = 0;
	if (!layers.n)
		fail("%s: its image (%.12s) is no longer here, so there is nothing to compare with", name, hex);

	int p[2];
	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	fflush(NULL);
	pid_t feed = fork();
	if (feed < 0)
		fail("fork: %s", strerror(errno));
	if (!feed) {		/* the layers, unpacked by the Mac's tar, one after another */
		close(p[0]);
		signal(SIGPIPE, SIG_DFL);
		for (int i = 0; i < layers.n; i++) {
			const char *v[] = { "tar", "--format", "pax", "-cf", "-", xasprintf("@%s", layers.v[i]), NULL };
			tar(-1, p[1], v);
			if (tar_status())
				_exit(1);
		}
		_exit(0);
	}
	close(p[1]);
	dup2(p[0], 0);
	close(p[0]);
	char *a[] = { "diff" };
	int status = own_run(name, 1, a, 1, 1);
	int null = open("/dev/null", O_RDONLY);
	dup2(null, 0);
	int st;
	while (waitpid(feed, &st, 0) < 0 && errno == EINTR)
		;
	return status ? status : !WIFEXITED(st) || WEXITSTATUS(st);
}

/*
 * linoxs share [--ro] NAME DIR: a Mac folder in a running machine, at the
 * same path as on the Mac, until it stops (decision 0023). Files opened
 * from the Dock and the Finder come in this way, so that what a program
 * saves is in the Mac's file.
 */
int container_share(int argc, char **argv)
{
	int ro = argc > 0 && !strcmp(argv[0], "--ro");

	argc -= ro, argv += ro;
	if (argc != 2 || *argv[0] == '-')
		fail("usage: linoxs share [--ro] NAME DIR");
	const char *name = must_find(argv[0]);
	char *dir = realpath(argv[1], NULL);
	struct stat st;
	if (!dir || stat(dir, &st))
		fail("%s: %s", argv[1], strerror(errno));
	if (!S_ISDIR(st.st_mode))
		fail("%s: not a folder", argv[1]);
	if (!is_up(name))
		fail("%s is not running", name);

	int started, s = reach(name, NULL, &started);
	if (s < 0)
		fail("%s is not running", name);
	struct buf b = { 0 };
	char *what = xasprintf("%s %s", ro ? "ro" : "rw", dir);
	put_frame(&b, 0, S_GRANT, 0, what, strlen(what));
	send_all(s, &b);
	struct ses_frame f;
	struct pollfd w = { .fd = s, .events = POLLIN };
	int ok = poll(&w, 1, 10000) > 0 && recv(s, &f, sizeof(f), MSG_WAITALL) == sizeof(f) &&
		 f.type == S_GRANT && f.arg == 1;
	close(s);
	if (!ok)
		fail("%s: cannot share it with %s (an older linoxs started it? linoxs stop %s, then try again)",
		     dir, name, name);
	char *v[] = { "share", dir, ro ? "ro" : "rw" };
	return own_run(name, 3, v, 0, 0);
}

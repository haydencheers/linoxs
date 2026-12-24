// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs apps NAME: the environment's graphical programs as Mac apps where
 * Spotlight finds them, in ~/Applications/Linux/NAME (LINOXS_APPS: another
 * place for ~/Applications/Linux). linoxs-window makes them (window/app.m)
 * from what the relay says of each program (guest/init/windows.c).
 *
 * The environment's file mac-apps, a word and its value on each line, says:
 *   key     in each of its apps, which find the environment by it, whatever
 *           that is called now
 *   dir     where they are
 *   stamp   the state of the programs' .desktop files that they are from
 *   option  of linoxs gui, one line each
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "cli.h"
#include "env.h"
#include "json.h"
#include "../guest/init/session.h"

extern char **environ;

uint64_t programs_stamp;	/* env.c: from the end of the last session */
/* What the apps are made with: another, and they are made again after the
 * next session (2: the files that each opens, 22 Dec 2026) */
#define APPS_MADE 2

struct apps {
	char *key, *dir;
	uint64_t stamp;
	struct list opts;
};

static int get(const char *file, struct apps *a)
{
	FILE *f = fopen(file, "r");
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;

	memset(a, 0, sizeof(*a));
	if (!f)
		return 0;
	while ((n = getline(&line, &cap, f)) > 0) {
		if (line[n - 1] == '\n')
			line[n - 1] = 0;
		char *v = strchr(line, ' ');
		if (!v)
			continue;
		*v++ = 0;
		if (!strcmp(line, "key"))
			a->key = strdup(v);
		else if (!strcmp(line, "dir"))
			a->dir = strdup(v);
		else if (!strcmp(line, "stamp"))
			a->stamp = strtoull(v, NULL, 16);
		else if (!strcmp(line, "option"))
			add(&a->opts, strdup(v));
	}
	free(line);
	fclose(f);
	return a->key && strlen(a->key) == 16 && a->dir && *a->dir == '/';
}

static void save(const char *name, const struct apps *a)
{
	char *tmp = file_of(name, "mac-apps.new");
	FILE *f = fopen(tmp, "w");

	if (!f)
		fail("%s: %s", tmp, strerror(errno));
	fprintf(f, "key %s\ndir %s\nstamp %llx\n", a->key, a->dir, (unsigned long long)a->stamp);
	for (int i = 0; i < a->opts.n; i++)
		fprintf(f, "option %s\n", a->opts.v[i]);
	if (ferror(f) | fclose(f) || rename(tmp, file_of(name, "mac-apps")))
		fail("%s: %s", tmp, strerror(errno));
}

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

/* Is this Mac app one of those with KEY? */
static int is_ours(const char *app, const char *key)
{
	static char b[1 << 20];
	size_t n = strlen(app);
	FILE *f = n > 4 && !strcmp(app + n - 4, ".app") ? fopen(xasprintf("%s/Contents/Info.plist", app), "r") : NULL;
	char *want = xasprintf("<string>%s</string>", key);

	if (!f)
		return 0;
	n = fread(b, 1, sizeof(b), f);
	fclose(f);
	return memmem(b, n, want, strlen(want)) != NULL;
}

/* Only what linoxs made. The folders go if nothing else is in them. */
static int remove_apps(const struct apps *a)
{
	DIR *d = opendir(a->dir);
	struct dirent *e;
	int n = 0;

	while (d && (e = readdir(d))) {
		char *app = xasprintf("%s/%s", a->dir, e->d_name);
		if (is_ours(app, a->key) && !nftw(app, remove_one, 16, FTW_DEPTH | FTW_PHYS))
			n++;
	}
	if (d)
		closedir(d);
	unlink(xasprintf("%s/.DS_Store", a->dir));
	if (!rmdir(a->dir)) {
		char *up = strdup(a->dir);
		*strrchr(up, '/') = 0;
		unlink(xasprintf("%s/.DS_Store", up));
		rmdir(up);
	}
	return n;
}

/* DIR is, or was, an environment's, which is being deleted */
void apps_removed(const char *dir)
{
	struct apps a;

	if (get(xasprintf("%s/mac-apps", dir), &a))
		remove_apps(&a);
}

void apps_renamed(const char *old, const char *name)
{
	struct apps a;
	char *base, *to, *end = xasprintf(" (%s).app", old);
	struct dirent *e;

	if (!get(file_of(name, "mac-apps"), &a))
		return;
	base = strrchr(a.dir, '/');
	to = xasprintf("%.*s/%s", (int)(base - a.dir), a.dir, name);
	if (!strcmp(base + 1, old) && !renamex_np(a.dir, to, RENAME_EXCL)) {
		a.dir = to;
		save(name, &a);
	}
	/* Those that have the environment's name in theirs */
	DIR *d = opendir(a.dir);
	while (d && (e = readdir(d))) {
		size_t n = strlen(e->d_name), k = strlen(end);
		char *app = xasprintf("%s/%s", a.dir, e->d_name);
		if (n > k && !strcmp(e->d_name + n - k, end) && is_ours(app, a.key))
			renamex_np(app, xasprintf("%s/%.*s (%s).app", a.dir, (int)(n - k), e->d_name, name), RENAME_EXCL);
	}
	if (d)
		closedir(d);
}

/* A folder of its own in LINOXS_APPS or ~/Applications/Linux */
static char *new_dir(const char *name)
{
	const char *e = getenv("LINOXS_APPS"), *h = getenv("HOME");
	char *up;

	if (!(e && *e)) {
		if (!h)
			fail("HOME is not set");
		mkdir(xasprintf("%s/Applications", h), 0700);
		up = xasprintf("%s/Applications/Linux", h);
	} else {
		up = strdup(e);
	}
	if (mkdir(up, 0755) && errno != EEXIST)
		fail("%s: %s", up, strerror(errno));
	up = absolute(up);
	if (strchr(up, '\n'))
		fail("%s: must not contain a line's end", up);
	for (int i = 1; i < 100; i++) {
		char *d = i > 1 ? xasprintf("%s/%s %d", up, name, i) : xasprintf("%s/%s", up, name);
		/* another store's environment may have the same name */
		if (!mkdir(d, 0755))
			return d;
		if (errno != EEXIST)
			fail("%s: %s", d, strerror(errno));
	}
	fail("%s: too many folders for %s", up, name);
}

/* Ask for all programs, and have linoxs-window make and remove apps */
static int renew(const char *name, struct apps *a)
{
	struct opts o = { 0 };
	struct buf req = { 0 };
	static char *prog[] = { "linoxs-apps" };
	int started, p[2], st;

	saved_options(name, &o);
	parse(&o, a->opts.n, (char **)a->opts.v);
	o.desktop = 1;
	build_request(name, &o, 0, 1, prog, &req);
	int s = reach(name, &o, &started);
	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (!pid) {
		char *exe = xasprintf("%s/linoxs-window", exe_dir());
		dup2(p[0], 0);
		close(p[0]);
		close(p[1]);
		close(s);
		hold_signals(0);
		execl(exe, exe, "--apps", absolute(dir_of(name)), xasprintf("%s/linoxs", exe_dir()), (char *)NULL);
		fprintf(stderr, "linoxs: %s: %s\n", exe, strerror(errno));
		_exit(125);
	}
	close(p[0]);
	dup2(p[1], 1);
	close(p[1]);
	signal(SIGPIPE, SIG_IGN);
	programs_stamp = 0;
	int status = attend(s, &req, S_OPEN, SES_APPS, 0);
	close(1);
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	if (status == 127)
		fail("%s was started by an older linoxs: linoxs env stop %s, then try again", name, name);
	if (status || !WIFEXITED(st) || WEXITSTATUS(st))
		return status ? status : 1;
	a->stamp = programs_stamp ^ APPS_MADE;
	save(name, a);
	return 0;
}

static int by_name(const void *x, const void *y)
{
	const struct js *a = *(struct js *const *)x, *b = *(struct js *const *)y;
	const struct js *an = js_get(a, "Name"), *bn = js_get(b, "Name");
	return strcasecmp(an ? an->s : "", bn ? bn->s : "");
}

/* linoxs apps NAME --format json: the Mac apps already made for NAME (linoxs
 * apps), each with its name and the .app to open, for the Linoxs app's grid.
 * No session: it reads what is on disk, so it works while NAME is stopped, and
 * is empty ([]) until linoxs apps has run for it once. */
static int apps_json(const char *name)
{
	struct apps a;
	struct js *all = js_arr();
	struct buf b = { 0 };

	if (get(file_of(name, "mac-apps"), &a) && a.dir && !access(a.dir, F_OK)) {
		DIR *d = opendir(a.dir);
		struct dirent *e;
		while (d && (e = readdir(d))) {
			size_t len = strlen(e->d_name);
			if (len <= 4 || strcmp(e->d_name + len - 4, ".app"))
				continue;
			struct js *o = js_obj();
			js_set(o, "Name", js_str(xasprintf("%.*s", (int)(len - 4), e->d_name)));
			js_set(o, "Path", js_str(xasprintf("%s/%s", a.dir, e->d_name)));
			js_add(all, o);
		}
		if (d)
			closedir(d);
		if (all->n)
			qsort(all->v, all->n, sizeof(*all->v), by_name);
	}
	js_print(&b, all, -1);
	put(&b, "\n", 1);
	fwrite(b.s, 1, b.len, stdout);
	return 0;
}

/* linoxs apps [OPTIONS] NAME, and linoxs apps --rm NAME */
int env_apps(int argc, char **argv)
{
	struct opts given = { 0 };
	struct apps a;

	/* --format json: just list what is on disk (above), name anywhere */
	for (int i = 0; i + 1 < argc; i++)
		if ((!strcmp(argv[i], "--format") || !strcmp(argv[i], "-f")) && !strcmp(argv[i + 1], "json")) {
			const char *name = NULL;
			int many = 0;
			for (int j = 0; j < argc; j++) {
				if (j == i || j == i + 1)
					continue;
				if (name) many = 1; else name = argv[j];
			}
			if (!name || many)
				fail("usage: linoxs apps NAME --format json");
			need(name);
			return apps_json(name);
		}

	int n = parse(&given, argc, argv);

	if (n != argc - 1)
		fail("usage: linoxs apps [OPTIONS | --rm] NAME");
	const char *name = argv[n], *file = file_of(name, "mac-apps");
	need(name);
	int have = get(file, &a);
	if (given.rm) {
		if (!have)
			fail("%s has no Mac apps from linoxs apps", name);
		unlink(file);
		int gone = remove_apps(&a);
		fprintf(stderr, "linoxs: removed %d Mac app%s of %s\n", gone, gone == 1 ? "" : "s", name);
		return 0;
	}
	if (n) {
		a.opts.n = 0;
		for (int i = 0; i < n; i++) {
			if (strchr(argv[i], '\n'))
				fail("an option for apps cannot have more than one line");
			add(&a.opts, argv[i]);
		}
	}
	if (!have) {
		uint8_t r[8];
		arc4random_buf(r, sizeof(r));
		a.key = xasprintf("%02x%02x%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
		a.dir = new_dir(name);
	} else if (access(a.dir, F_OK)) {	/* deleted in the Finder */
		a.dir = new_dir(name);
	}
	save(name, &a);
	desktop_refresh(name);	/* a desktop made before desktops had an entry */
	return renew(name, &a);
}

/* A desktop made by an older linoxs: bring its scripts and entry up to date,
 * once (linoxs-desktop's up_to_date). For linoxs apps, and for linoxs gui:
 * its Mac app and the Dock open it with that, not with linoxs desktop */
void desktop_refresh(const char *name)
{
	if (access(file_of(name, "desktop"), F_OK) || !access(file_of(name, "desktop-v6"), F_OK))
		return;
	char *argv2[] = { "/bin/sh", xasprintf("%s/linoxs-desktop", exe_dir()), "refresh", (char *)name, NULL };
	pid_t pid;
	int st;
	if (!posix_spawn(&pid, argv2[0], NULL, NULL, argv2, environ))
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
}

/* A session has ended: were programs installed or removed? */
void apps_follow(const char *name)
{
	struct apps a;
	posix_spawn_file_actions_t f;
	pid_t pid;
	int st;

	/* Not for the sessions of linoxs desktop's updates, which linoxs apps
	 * itself starts (desktop_refresh): they would start it again */
	const char *follow = getenv("LINOXS_APPS_FOLLOW");
	if ((follow && !strcmp(follow, "0")) || !programs_stamp || !get(file_of(name, "mac-apps"), &a) || a.stamp == (programs_stamp ^ APPS_MADE) || access(a.dir, F_OK))
		return;
	char *argv[] = { xasprintf("%s/linoxs", exe_dir()), "apps", (char *)name, NULL };
	posix_spawn_file_actions_init(&f);
	posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&f, 2, 1);
	if (!posix_spawn(&pid, argv[0], &f, NULL, argv, environ))
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs up: the environment that a project's linoxs.conf describes (decision
 * 0017). Besides an environment's own files, envs/NAME/ then has:
 *   project       the project's directory
 *   project.conf  the linoxs.conf that the user agreed to
 *   project.done  its setup commands have all run
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "env.h"

#define CONF "linoxs.conf"
#define WORK "/work"

/* What a project may say: create's options of these names */
static const char *const words[] = { "image", "publish", "env", "env-file", "volume", "mem", "memory",
	"cpus", "size", "workdir", "user", "hostname", "add-host", "tmpfs", "shm-size", "ulimit",
	"sysctl", "dns", "init", "no-net", NULL };

struct project {
	char *dir, *text;
	const char *name;
	struct list options, setup;
};

/* The user reads this file before agreeing to it. So nothing in it may look
 * like something else: no control characters, nor those that turn text round. */
static void readable(const char *text, size_t len)
{
	int line = 1;

	if (strlen(text) != len)
		fail(CONF ": has a zero byte");
	for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
		if (*p == '\n')
			line++;
		else if ((*p < ' ' && *p != '\t') || *p == 127 || (*p == 0xc2 && p[1] >= 0x80 && p[1] < 0xa0) ||
			 (*p == 0xe2 && p[1] == 0x80 && p[2] >= 0x8b && p[2] <= 0xae) ||
			 (*p == 0xe2 && p[1] == 0x81 && p[2] >= 0xa0 && p[2] <= 0xaf))
			fail(CONF ":%d: has a character that cannot be seen", line);
	}
}

static char *read_all(const char *path, size_t *len)
{
	struct buf b = { 0 };
	char part[4096];
	ssize_t n;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return NULL;
	while ((n = read(fd, part, sizeof(part))) > 0) {
		put(&b, part, (size_t)n);
		if (b.len > 1 << 20)
			fail("%s: too long", path);
	}
	if (n < 0)
		fail("%s: %s", path, strerror(errno));
	close(fd);
	*len = b.len;
	put(&b, "", 1);
	return b.s;
}

static void understand(struct project *p)
{
	char *copy = strdup(p->text), *next = copy, *l;

	for (int n = 1; (l = strsep(&next, "\n")); n++) {
		size_t end = strlen(l), k;
		int i = 0;

		l += strspn(l, " \t");
		for (end = strlen(l); end && strchr(" \t", l[end - 1]); )
			l[--end] = 0;
		if (!*l || *l == '#')
			continue;
		k = strcspn(l, " \t");
		char *word = strndup(l, k), *value = l + k + strspn(l + k, " \t");
		int flag = !strcmp(word, "no-net");
		if (!!*value == flag)
			fail(CONF ":%d: %s %s", n, word, flag ? "takes no value" : "needs a value");
		if (!strcmp(word, "setup")) {
			add(&p->setup, value);
			continue;
		}
		if (!strcmp(word, "name")) {
			if (!good_name(value))
				fail(CONF ":%d: %s: not a name for an environment", n, value);
			p->name = value;
			continue;
		}
		while (words[i] && strcmp(words[i], word))
			i++;
		if (!words[i])
			fail(CONF ":%d: %s: not known here (decision 0017 has the list)", n, word);
		add(&p->options, flag ? "--no-net" : xasprintf("--%s=%s", word, value));
	}
}

/* linoxs.conf here, or in the nearest directory above */
static void find(struct project *p)
{
	char *dir = realpath(".", NULL);
	size_t len;

	if (!dir)
		fail("this directory: %s", strerror(errno));
	for (;;) {
		p->text = read_all(xasprintf("%s/" CONF, !strcmp(dir, "/") ? "" : dir), &len);
		if (p->text)
			break;
		if (errno != ENOENT)
			fail("%s/" CONF ": %s", dir, strerror(errno));
		char *up = strrchr(dir, '/');
		if (!up[1])
			fail("no " CONF " here or above. The smallest one is a line like: image debian:13");
		up[up == dir] = 0;
	}
	if (!strcmp(dir, "/"))
		fail(CONF " in / would share all of the Mac");
	if (strchr(dir, ':'))
		fail("%s: a directory with a colon cannot be shared", dir);
	p->dir = dir;
	readable(p->text, len);
	understand(p);
}

/* The environment made for DIR, or NULL */
static const char *made_for(const char *dir)
{
	DIR *d = opendir(xasprintf("%s/envs", home()));
	const char *name = NULL;
	struct dirent *e;

	while (d && !name && (e = readdir(d))) {
		if (!env_exists(e->d_name))
			continue;
		const char *of = read_line(file_of(e->d_name, "project"));
		if (of && !strcmp(of, dir))
			name = strdup(e->d_name);
	}
	if (d)
		closedir(d);
	return name;
}

static const char *new_name(const struct project *p)
{
	const char *base = strrchr(p->dir, '/') + 1;
	char name[48];
	size_t n = 0;

	if (p->name) {
		if (env_exists(p->name))
			fail("%s already exists, and is not this project's", p->name);
		return p->name;
	}
	for (; *base && n < sizeof(name) - 1; base++) {
		char c = *base;
		int plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		if (plain || (n && strchr("_.-", c)))
			name[n++] = c;
		else if (n && name[n - 1] != '-')
			name[n++] = '-';
	}
	name[n] = 0;
	if (!n)
		strcpy(name, "project");
	if (!env_exists(name))
		return strdup(name);
	for (int i = 2; ; i++) {
		char *s = xasprintf("%s-%d", name, i);
		if (!env_exists(s))
			return s;
	}
}

/* Is PATH, where its links lead, in the project? */
static int inside(const struct project *p, const char *path)
{
	char *real = realpath(path, NULL);
	size_t n = strlen(p->dir);

	return real && !strncmp(real, p->dir, n) && (!real[n] || real[n] == '/');
}

static void show(const struct project *p, const struct opts *o)
{
	char *copy = strdup(p->text), *next = copy, *l;
	struct list vols = { 0 };

	volumes(&o->vols, &vols);	/* as they will be used: absolute */
	fprintf(stderr, "%s/" CONF ":\n\n", p->dir);
	while ((l = strsep(&next, "\n")))
		if (*l)
			fprintf(stderr, "    %s\n", l);
	fprintf(stderr, "\nThis project's folder will be shared, as " WORK ". Programs there can change it.\n");
	for (int i = 0; i < vols.n; i++) {
		char *from = strndup(vols.v[i], strcspn(vols.v[i], ":"));
		if (*from == '/' && !inside(p, from)) {
			char *real = realpath(from, NULL);	/* where a link leads */
			fprintf(stderr, "NOTE: shares a folder of this Mac outside the project: %s\n", real ? real : from);
		}
	}
	for (int i = 0; i < o->env_files.n; i++)
		if (!inside(p, o->env_files.v[i]))
			fprintf(stderr, "NOTE: reads a file outside the project: %s\n", absolute(o->env_files.v[i]));
	if (p->setup.n)
		fprintf(stderr, "The setup commands run as root in the environment, not on the Mac.\n");
}

static void agree(int yes, const char *what)
{
	char line[16] = "";

	if (yes)
		return;
	if (!isatty(0) || !isatty(2))
		fail("nobody to ask: read " CONF ", then linoxs up --yes");
	fprintf(stderr, "\n%s [y/N] ", what);
	if (!fgets(line, sizeof(line), stdin) || (line[0] != 'y' && line[0] != 'Y'))
		fail("nothing was done");
}

static void keep(const char *name, const char *file, const char *text)
{
	char *path = file_of(name, file), *next = xasprintf("%s.new", path);
	FILE *f = fopen(next, "w");

	if (!f || fputs(text, f) < 0 || fclose(f) || rename(next, path))
		fail("%s: %s", path, strerror(errno));
}

/* All setup commands, in one go, without the terminal's input */
static void set_up(const struct project *p, const char *name)
{
	static char *opts[] = { "-u", "0", "-e", "DEBIAN_FRONTEND=noninteractive" };
	static const char script[] = "all=$#; n=0; for c; do n=$((n + 1))\n"
		"printf 'linoxs: setup %d of %d: %s\\n' $n $all \"$c\" >&2\n"
		"/bin/sh -c \"$c\" || { s=$?; printf 'linoxs: setup %d failed (%d)\\n' $n $s >&2; exit $s; }; done";
	struct list a = { 0 };
	int st = 0;

	add(&a, "/bin/sh");
	add(&a, "-c");
	add(&a, script);
	add(&a, "sh");
	for (int i = 0; i < p->setup.n; i++)
		add(&a, p->setup.v[i]);
	if (p->setup.n) {
		void (*was)(int) = signal(SIGINT, SIG_IGN);	/* it is for the commands */
		pid_t pid = fork();
		if (pid < 0)
			fail("fork: %s", strerror(errno));
		if (!pid) {
			struct opts o = { 0 };
			int null = open("/dev/null", O_RDONLY);
			signal(SIGINT, was);
			dup2(null, 0);
			close(null);
			exit(env_run(name, &o, 4, opts, a.n, (char **)a.v));
		}
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
		signal(SIGINT, was);
		if (st)
			fail("%s is not set up. Change " CONF " if need be; linoxs up tries again, "
			     "from the first setup command", name);
	}
	keep(name, "project.done", "");
}

int env_up(int argc, char **argv)
{
	struct project p = { 0 };
	struct opts o = { 0 };
	int yes = argc && (!strcmp(argv[0], "--yes") || !strcmp(argv[0], "-y"));
	size_t len;

	argc -= yes;
	argv += yes;
	if (argc && !strcmp(argv[0], "--"))
		argc--, argv++;
	else if (argc && argv[0][0] == '-')
		fail("usage: linoxs up [--yes] [PROGRAM [ARGS...]]");
	find(&p);
	char *here = realpath(".", NULL);
	if (chdir(p.dir))		/* paths in the file start there */
		fail("%s: %s", p.dir, strerror(errno));
	parse(&o, p.options.n, (char **)p.options.v);
	if (!o.image)
		fail(CONF ": names no image");

	const char *name = made_for(p.dir);
	char *before = name ? read_all(file_of(name, "project.conf"), &len) : NULL;
	int same = before && !strcmp(before, p.text);
	int done = name && !access(file_of(name, "project.done"), F_OK);

	if (!name) {
		name = new_name(&p);
		show(&p, &o);
		agree(yes, xasprintf("Make the environment %s from it?", name));
		add(&o.vols, xasprintf("%s:" WORK, p.dir));
		if (!o.workdir)
			o.workdir = WORK;
		env_make(name, &o, 0, NULL, NULL);
		keep(name, "project.conf", p.text);
		keep(name, "project", xasprintf("%s\n", p.dir));
		fprintf(stderr, "linoxs: created %s from %s\n", name, o.image);
	} else if (!done && !same) {
		show(&p, &o);
		agree(yes, xasprintf("Go on setting up %s with it? Only its setup commands count now", name));
		keep(name, "project.conf", p.text);
	} else if (!same) {
		fprintf(stderr, "linoxs: " CONF " has changed since %s was made. To make it again, without what "
			"was changed inside: linoxs env rm %s, then linoxs up\n", name, name);
	}
	if (!done)
		set_up(&p, name);

	/* where one is in the project */
	struct opts none = { 0 };
	char *sub = !o.workdir || !strcmp(o.workdir, WORK) ? xasprintf(WORK "%s", here + strlen(p.dir)) : NULL;
	char *at[] = { "-w", sub };
	static char *sh[] = { "/bin/sh", "-c", "command -v bash >/dev/null && exec bash; exec sh" };
	return env_run(name, &none, sub ? 2 : 0, at, argc ? argc : 3, argc ? argv : sh);
}

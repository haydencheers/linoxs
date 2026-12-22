// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs build, as docker build (decision 0026). BuildKit does the work, in
 * a container that lasts for one build: the image moby/buildkit, fetched
 * from Docker Hub like any other and not part of linoxs, runs
 * buildctl-daemonless.sh, which starts its buildkitd for this build only.
 * Its cache is the named volume linoxs-buildkit, so a second build reuses
 * what the first made. Only one machine at a time can have a volume: a build
 * while another runs takes linoxs-buildkit-2, and so on. The result is an OCI archive, which linoxs load puts
 * in the store under each -t name.
 */
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.h"
#include "env.h"

#define BUILDKIT "moby/buildkit:v0.35.2"	/* LINOXS_BUILDKIT: another */
#define CACHE "linoxs-buildkit"

static const char *build_usage =
	"usage: linoxs build [OPTIONS] DIR|-\n"
	"  -t, --tag NAME[:TAG]      the image's name (more than one: all of them);\n"
	"                            without: the folder's name\n"
	"  -f, --file FILE           the Dockerfile (default DIR/Dockerfile; - : standard input)\n"
	"      --build-arg NAME[=VALUE]   a value for ARG (NAME alone: its value here)\n"
	"      --target STAGE        build up to this stage\n"
	"      --label NAME=VALUE    a label on the image\n"
	"      --secret id=ID,src=FILE|env=NAME   for RUN --mount=type=secret\n"
	"      --no-cache            build every step again\n"
	"      --pull                fetch the FROM images again\n"
	"  -o, --output DIR          the files of the result in DIR, not an image\n"
	"  -q, --quiet               no progress, only the name at the end\n"
	"      --progress auto|plain|tty|quiet\n"
	"  -m, --memory SIZE         for the build's machine (default 4G)\n"
	"DIR is a folder of this Mac; - reads a Dockerfile from standard input,\n"
	"without other files. Builds are for linux/arm64.\n";

/* Run linoxs ARGS; its status */
static int self(struct list *a, int in)
{
	add(a, NULL);
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0) {
		if (in >= 0)
			dup2(in, 0);
		execv(a->v[0], (char *const *)a->v);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 125;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static struct list cmd(const char *first)
{
	struct list a = { 0 };
	add(&a, xasprintf("%s/linoxs", exe_dir()));
	add(&a, first);
	return a;
}

/* docker's forms: -t NAME, -tNAME, --tag NAME, --tag=NAME */
static const char *value(int argc, char **argv, int *i, const char *s, const char *l)
{
	const char *o = argv[*i];
	size_t n = strlen(l);

	if (!strcmp(o, l) || (s && !strcmp(o, s))) {
		if (*i + 1 >= argc)
			fail("build: %s needs a value", o);
		return argv[++*i];
	}
	if (!strncmp(o, l, n) && o[n] == '=')
		return o + n + 1;
	if (s && !strncmp(o, s, 2) && o[1] != '-' && o[2])
		return o + 2;
	return NULL;
}

/* A file with what came on standard input */
static void save_stdin(const char *path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	char b[65536];
	ssize_t n;

	if (fd < 0)
		fail("%s: %s", path, strerror(errno));
	while ((n = read(0, b, sizeof(b))) > 0)
		if (write(fd, b, (size_t)n) != n)
			fail("%s: %s", path, strerror(errno));
	close(fd);
}

/* The folder's name as an image's: lower case, with what names allow */
static char *name_of(const char *dir)
{
	char *b = xasprintf("%s", dir), *s = xasprintf("%s", basename(b)), *o = s;

	for (char *p = s; *p; p++) {
		char c = *p >= 'A' && *p <= 'Z' ? (char)(*p - 'A' + 'a') : *p;
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || ((c == '.' || c == '_' || c == '-') && o > s))
			*o++ = c;
	}
	*o = 0;
	return xasprintf("%s:latest", *s ? s : "linoxs-build");
}

static char *tmp;	/* this build's own files, gone when we end */

/* The first cache that no build is using */
static char *free_cache(void)
{
	for (int k = 1; k <= 16; k++) {
		char *name = k == 1 ? xasprintf("%s", CACHE) : xasprintf("%s-%d", CACHE, k);
		int fd = open(xasprintf("%s/volumes/%s/lock", home(), name), O_RDWR);
		if (fd < 0)
			return name;	/* not made yet: run makes it */
		int ok = !flock(fd, LOCK_EX | LOCK_NB);
		close(fd);
		if (ok)
			return name;
	}
	fail("build: 16 builds run already; wait for one to end");
}

static void remove_tree(const char *dir)
{
	struct list a = { 0 };
	add(&a, "/bin/rm");
	add(&a, "-rf");
	add(&a, dir);
	add(&a, NULL);
	pid_t pid = fork();
	if (pid == 0) {
		execv(a.v[0], (char *const *)a.v);
		_exit(127);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

static void clean(void)
{
	if (tmp)
		remove_tree(tmp);
	tmp = NULL;
}

int build_cmd(int argc, char **argv)
{
	struct list tags = { 0 }, opts = { 0 }, vols = { 0 };
	const char *dir = NULL, *file = NULL, *out = NULL, *progress = NULL, *mem = "4G";
	int quiet = 0;

	for (int i = 0; i < argc; i++) {
		const char *a = argv[i], *v;
		if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			fputs(build_usage, stdout);
			return 0;
		} else if ((v = value(argc, argv, &i, "-t", "--tag"))) {
			add(&tags, v);
		} else if ((v = value(argc, argv, &i, "-f", "--file"))) {
			file = v;
		} else if ((v = value(argc, argv, &i, NULL, "--build-arg"))) {
			const char *eq = strchr(v, '=');
			if (eq)
				add(&opts, xasprintf("build-arg:%s", v));
			else if (getenv(v))
				add(&opts, xasprintf("build-arg:%s=%s", v, getenv(v)));
		} else if ((v = value(argc, argv, &i, NULL, "--target"))) {
			add(&opts, xasprintf("target=%s", v));
		} else if ((v = value(argc, argv, &i, NULL, "--label"))) {
			add(&opts, xasprintf("label:%s", v));
		} else if ((v = value(argc, argv, &i, NULL, "--secret"))) {
			char *id = NULL, *src = NULL, *envname = NULL, *w = xasprintf("%s", v), *k;
			while ((k = strsep(&w, ","))) {
				if (!strncmp(k, "id=", 3))
					id = k + 3;
				else if (!strncmp(k, "src=", 4) || !strncmp(k, "source=", 7))
					src = strchr(k, '=') + 1;
				else if (!strncmp(k, "env=", 4))
					envname = k + 4;
				else if (strncmp(k, "type=", 5))
					fail("build: --secret %s: id=ID with src=FILE or env=NAME", v);
			}
			if (!id || !*id)
				id = envname ? envname : src ? basename(xasprintf("%s", src)) : NULL;
			if (!id || (!src && !envname))
				fail("build: --secret %s: id=ID with src=FILE or env=NAME", v);
			add(&vols, xasprintf("%s|%s|%s", id, src ? absolute(src) : "", envname ? envname : ""));
		} else if (!strcmp(a, "--no-cache")) {
			add(&opts, "--no-cache");
		} else if (!strcmp(a, "--pull")) {
			add(&opts, "image-resolve-mode=pull");
		} else if ((v = value(argc, argv, &i, "-o", "--output"))) {
			if (!strncmp(v, "type=local,dest=", 16))
				v += 16;
			else if (!strncmp(v, "dest=", 5))
				v += 5;
			if (strchr(v, '=') || strchr(v, ','))
				fail("build: --output %s: only a folder (type=local)", v);
			out = v;
		} else if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) {
			quiet = 1;
		} else if ((v = value(argc, argv, &i, NULL, "--progress"))) {
			if (strcmp(v, "auto") && strcmp(v, "plain") && strcmp(v, "tty") && strcmp(v, "quiet"))
				fail("build: --progress %s: auto, plain, tty or quiet", v);
			progress = v;
		} else if ((v = value(argc, argv, &i, "-m", "--memory"))) {
			mem = v;
		} else if ((v = value(argc, argv, &i, NULL, "--platform"))) {
			if (strcmp(v, "linux/arm64") && strcmp(v, "linux/arm64/v8"))
				fail("build: --platform %s: linoxs builds for linux/arm64 only", v);
		} else if (a[0] == '-' && a[1]) {
			fail("build: %s is not an option linoxs has (linoxs build --help)", a);
		} else if (dir) {
			fail("%s", build_usage);
		} else {
			dir = a;
		}
	}
	if (!dir)
		fail("%s", build_usage);
	if (strstr(dir, "://") || !strncmp(dir, "git@", 4))
		fail("build: %s: a folder of this Mac, or -; linoxs does not fetch contexts", dir);
	if (!strcmp(dir, "-") && file && !strcmp(file, "-"))
		fail("build: one of DIR and -f can be -, not both");

	tmp = xasprintf("%s/tmp/build-%d", home(), (int)getpid());
	if (mkdir(xasprintf("%s/tmp", home()), 0700) && errno != EEXIST)
		fail("%s/tmp: %s", home(), strerror(errno));
	if (mkdir(tmp, 0700) || mkdir(xasprintf("%s/out", tmp), 0700) || mkdir(xasprintf("%s/df", tmp), 0700))
		fail("%s: %s", tmp, strerror(errno));
	atexit(clean);

	/* What BuildKit sees: the context at /ctx, the Dockerfile's folder at /df */
	char *ctx, *dfdir, *dfname;
	if (!strcmp(dir, "-")) {
		ctx = xasprintf("%s/df", tmp);
		save_stdin(xasprintf("%s/Dockerfile", ctx));
	} else {
		struct stat st;
		ctx = absolute(dir);
		if (stat(ctx, &st) || !S_ISDIR(st.st_mode))
			fail("build: %s: not a folder", dir);
	}
	if (file && !strcmp(file, "-")) {
		dfdir = xasprintf("%s/df", tmp);
		dfname = "Dockerfile";
		save_stdin(xasprintf("%s/Dockerfile", dfdir));
	} else if (file) {
		char *f = absolute(file), *d = xasprintf("%s", f), *b = xasprintf("%s", f);
		if (access(f, R_OK))
			fail("build: %s: %s", file, strerror(errno));
		dfdir = xasprintf("%s", dirname(d));
		dfname = xasprintf("%s", basename(b));
	} else {
		dfdir = ctx;
		dfname = "Dockerfile";
		if (access(xasprintf("%s/Dockerfile", ctx), R_OK) && access(xasprintf("%s/dockerfile", ctx), R_OK))
			fail("build: %s has no Dockerfile (-f FILE names another)", dir);
		if (access(xasprintf("%s/Dockerfile", ctx), R_OK))
			dfname = "dockerfile";
	}

	const char *img = getenv("LINOXS_BUILDKIT") ? getenv("LINOXS_BUILDKIT") : BUILDKIT;
	struct list r = cmd("run");
	add(&r, "--rm");
	add(&r, "--privileged");	/* buildkitd makes containers of its own */
	add(&r, "-m");
	add(&r, mem);
	add(&r, "-v");
	add(&r, xasprintf("%s:/var/lib/buildkit", free_cache()));
	add(&r, "-v");
	add(&r, xasprintf("%s:/ctx:ro", ctx));
	add(&r, "-v");
	add(&r, xasprintf("%s:/df:ro", dfdir));
	if (out && mkdir(out, 0755) && errno != EEXIST)
		fail("build: %s: %s", out, strerror(errno));
	add(&r, "-v");
	add(&r, xasprintf("%s:/out", out ? absolute(out) : xasprintf("%s/out", tmp)));
	struct list sec = { 0 };
	for (int i = 0; i < vols.n; i++) {
		char *s = xasprintf("%s", vols.v[i]), *id = strsep(&s, "|"), *src = strsep(&s, "|"), *envname = s;
		if (!*src) {	/* its value in a file of our own, for the build only */
			const char *val = getenv(envname);
			if (!val)
				fail("build: --secret: %s is not set", envname);
			src = xasprintf("%s/secret-%d", tmp, i);
			int fd = open(src, O_WRONLY | O_CREAT | O_TRUNC, 0600);
			if (fd < 0 || write(fd, val, strlen(val)) != (ssize_t)strlen(val))
				fail("build: --secret: %s", strerror(errno));
			close(fd);
		} else if (access(src, R_OK)) {
			fail("build: --secret: %s: %s", src, strerror(errno));
		}
		add(&r, "-v");
		add(&r, xasprintf("%s:/run/linoxs-secrets/%d:ro", src, i));
		add(&sec, xasprintf("id=%s,src=/run/linoxs-secrets/%d", id, i));
	}
	add(&r, "--entrypoint");
	add(&r, "buildctl-daemonless.sh");
	add(&r, img);
	add(&r, "build");
	add(&r, "--frontend");
	add(&r, "dockerfile.v0");
	add(&r, "--local");
	add(&r, "context=/ctx");
	add(&r, "--local");
	add(&r, "dockerfile=/df");
	add(&r, "--opt");
	add(&r, xasprintf("filename=%s", dfname));
	add(&r, "--opt");
	add(&r, "platform=linux/arm64");
	for (int i = 0; i < opts.n; i++) {
		if (!strcmp(opts.v[i], "--no-cache")) {
			add(&r, "--no-cache");
			continue;
		}
		add(&r, "--opt");
		add(&r, opts.v[i]);
	}
	for (int i = 0; i < sec.n; i++) {
		add(&r, "--secret");
		add(&r, sec.v[i]);
	}
	add(&r, xasprintf("--progress=%s", quiet ? "quiet" : progress ? progress : "auto"));
	add(&r, "--output");
	add(&r, out ? "type=local,dest=/out" : "type=oci,dest=/out/image.tar");

	int null = open("/dev/null", O_RDONLY);
	int st = self(&r, null);
	close(null);
	if (st) {
		if (st == 125 || st == 127)
			fprintf(stderr, "linoxs: build: BuildKit did not run (%d)\n", st);
		return st;
	}
	if (out)
		return 0;

	/* The image, under its first name; the others are tags of it */
	if (!tags.n)
		add(&tags, strcmp(dir, "-") ? name_of(ctx) : "linoxs-build:latest");
	struct list l = cmd("load");
	add(&l, xasprintf("%s/out/image.tar", tmp));
	add(&l, tags.v[0]);
	if (quiet) {	/* only the name, on standard output */
		int saved = dup(2), n = open("/dev/null", O_WRONLY);
		dup2(n, 2);
		st = self(&l, -1);
		dup2(saved, 2);
		close(saved);
		close(n);
	} else {
		st = self(&l, -1);
	}
	for (int i = 1; !st && i < tags.n; i++) {
		struct list t = cmd("tag");
		add(&t, tags.v[0]);
		add(&t, tags.v[i]);
		st = self(&t, -1);
	}
	clean();
	if (!st && quiet)
		printf("%s\n", tags.v[0]);
	return st;
}

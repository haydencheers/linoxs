// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs compose: running a project in one machine (plan R.8, decision 0021).
 *
 * The machine is an environment, compose-PROJECT, made from alpine:3.21 with
 * iproute2 and nftables, and guest/compose/linoxs-compose in
 * /usr/local/bin. Its options, written here at each up, carry:
 *   - each service's root: a volume PROJECT_SERVICE_root, a clone of its
 *     image's disk (remade when the image changes), at /srv/compose-disks/S;
 *   - the project's named volumes, PROJECT_NAME (as compose names them), at
 *     /srv/compose-vol/NAME;
 *   - folders and files of the Mac, at /srv/compose-bind/N;
 *   - the published ports, -p [ADDR:]HOST:HOST, which nftables sends on.
 * Then linoxs writes the spec to /srv/compose/spec and has linoxs-compose
 * start the services.
 */
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.h"
#include "compose.h"
#include "env.h"
#include "json.h"

#define BASE_IMAGE "alpine:3.21"
#define HELPER "/usr/local/bin/linoxs-compose"

/* ---- linoxs itself ---- */

static int quiet;	/* self's output to /dev/null */

/* Run linoxs ARGS; INPUT (if any) is its standard input. Its status. */
static int self(const char *input, const char *first, ...)
{
	struct list a = { 0 };
	va_list ap;
	int p[2] = { -1, -1 };

	add(&a, xasprintf("%s/linoxs", exe_dir()));
	va_start(ap, first);
	for (const char *w = first; w; w = va_arg(ap, const char *))
		add(&a, w);
	va_end(ap);
	add(&a, NULL);
	if (input && pipe(p))
		fail("pipe: %s", strerror(errno));
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0) {
		if (quiet) {
			int null = open("/dev/null", O_WRONLY);
			dup2(null, 1);
			dup2(null, 2);
		}
		if (input) {
			dup2(p[0], 0);
			close(p[0]);
			close(p[1]);
		}
		execv(a.v[0], (char *const *)a.v);
		_exit(127);
	}
	if (input) {
		close(p[0]);
		size_t n = strlen(input);
		for (size_t at = 0; at < n;) {
			ssize_t w = write(p[1], input + at, n - at);
			if (w <= 0)
				break;
			at += (size_t)w;
		}
		close(p[1]);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static const char *machine(const struct project *p)
{
	return xasprintf("compose-%s", p->name);
}

/* ---- the spec ---- */

static void field(struct buf *b, const char *k, const char *v)
{
	puts_(b, k);
	puts_(b, " ");
	for (const char *c = v; *c; c++) {
		if (*c == '\n')
			puts_(b, "\\n");
		else if (*c == '\\')
			puts_(b, "\\\\");
		else
			put(b, c, 1);
	}
	puts_(b, "\n");
}

/* NAME=VALUE: a later NAME replaces an earlier */
static void env_put(struct list *env, const char *kv)
{
	size_t n = strcspn(kv, "=");
	for (int i = 0; i < env->n; i++)
		if (!strncmp(env->v[i], kv, n) && env->v[i][n] == '=') {
			env->v[i] = kv;
			return;
		}
	add(env, kv);
}

static void env_file_into(struct list *env, const char *path)
{
	FILE *f = fopen(path, "r");
	char line[8192];

	if (!f)
		fail("env_file %s: %s", path, strerror(errno));
	while (fgets(line, sizeof(line), f)) {
		char *s = line;
		s[strcspn(s, "\r\n")] = 0;
		while (*s == ' ' || *s == '\t')
			s++;
		if (!*s || *s == '#' || !strchr(s, '='))
			continue;
		char *eq = strchr(s, '='), *v = eq + 1;
		size_t vl = strlen(v);
		if (vl >= 2 && (*v == '"' || *v == '\'') && v[vl - 1] == *v) {
			v[vl - 1] = 0;
			v++;
		}
		*eq = 0;
		env_put(env, xasprintf("%s=%s", s, v));
	}
	fclose(f);
}

static int is_path(const char *src)
{
	return *src == '/' || *src == '.' || *src == '~';
}

static const char *mac_path(const struct project *p, const char *src)
{
	if (*src == '~')
		return xasprintf("%s%s", getenv("HOME") ? getenv("HOME") : "", src + 1);
	if (*src == '/')
		return src;
	return absolute(xasprintf("%s/%s", p->dir, src));
}

static const char *volume_name(const struct project *p, const char *v)
{
	for (int i = 0; i < p->external.n; i++)
		if (!strcmp(p->external.v[i], v))
			return v;
	return xasprintf("%s_%s", p->name, v);
}

/* The health check: the file's, and what it leaves out, the image's (as
 * docker). Spec lines health-cmd (docker's Test, one word a line) and the
 * times in ms. */
static void health_spec(struct buf *b, const struct service *s, const char *img)
{
	const char *id = strrchr(img, '/') ? strrchr(img, '/') + 1 : img;
	struct js *ih = js_get(js_get(image_config(id), "config"), "Healthcheck");
	struct list test = s->health_test;

	if (!test.n && ih && js_get(ih, "Test") && js_get(ih, "Test")->t == JS_ARR) {
		struct js *t = js_get(ih, "Test");
		for (int i = 0; i < t->n; i++)
			if (t->v[i]->t == JS_STR)
				add(&test, t->v[i]->s);
	}
	if (!test.n || !strcmp(test.v[0], "NONE"))
		return;
	for (int i = 0; i < test.n; i++)
		field(b, "health-cmd", test.v[i]);
	static const char *const keys[] = { "Interval", "Timeout", "StartPeriod", "StartInterval" },
				 *const words[] = { "health-interval", "health-timeout", "health-start-period",
						    "health-start-interval" };
	const long long mine[] = { s->h_interval, s->h_timeout, s->h_start, s->h_start_interval };
	for (int i = 0; i < 4; i++) {
		struct js *v = js_get(ih, keys[i]);
		long long ns = s->has_health && mine[i] >= 0 ? mine[i] : v && v->t == JS_NUM ? atoll(v->s) : -1;
		if (ns > 0)
			field(b, words[i], xasprintf("%lld", ns / 1000000));
	}
	struct js *r = js_get(ih, "Retries");
	int retries = s->h_retries ? s->h_retries : r && r->t == JS_NUM ? atoi(r->s) : 0;
	if (retries > 0)
		field(b, "health-retries", xasprintf("%d", retries));
}

/* Order: those a service depends on first (or fail on a loop) */
static void order(struct project *p, int *out)
{
	int done[MAX_SERVICES] = { 0 }, n = 0;

	while (n < p->n) {
		int moved = 0;
		for (int i = 0; i < p->n; i++) {
			if (done[i])
				continue;
			int ready = 1;
			for (int d = 0; d < p->s[i].depends.n; d++) {
				int found = 0;
				for (int k = 0; k < p->n; k++)
					if (!strcmp(p->s[k].name, p->s[i].depends.v[d])) {
						found = 1;
						ready &= done[k];
					}
				if (!found)
					fail("service %s depends on %s, which is not in the file", p->s[i].name,
					     p->s[i].depends.v[d]);
			}
			if (ready) {
				done[i] = 1;
				out[n++] = i;
				moved = 1;
			}
		}
		if (!moved)
			fail("services depend on each other in a circle");
	}
}

/* A port of the file: "[IP:]HOST:CONTAINER[/PROTO]" or "CONTAINER" */
static void port_of(const char *spec, const char **ip, int *host, int *cont, const char **proto)
{
	char *s = strdup(spec), *slash = strchr(s, '/');
	*proto = "tcp";
	if (slash) {
		*slash = 0;
		*proto = slash + 1;
		if (strcmp(*proto, "tcp") && strcmp(*proto, "udp"))
			fail("port %s: tcp or udp", spec);
	}
	char *parts[3];
	int n = 0;
	for (char *w; n < 3 && (w = strsep(&s, ":"));)
		parts[n++] = w;
	if (s || !n)
		fail("port %s: [ADDR:]HOST:CONTAINER, IPv4, no ranges", spec);
	*ip = n == 3 ? parts[0] : NULL;
	*cont = atoi(parts[n - 1]);
	*host = n >= 2 ? atoi(parts[n - 2]) : *cont;
	if (*host <= 0 || *host > 65535 || *cont <= 0 || *cont > 65535 || strchr(parts[n - 1], '-'))
		fail("port %s: [ADDR:]HOST:CONTAINER, IPv4, no ranges", spec);
}

struct plan {
	struct buf spec;
	struct list options;		/* the machine's */
	struct list roots;		/* volumes that are services' roots */
};

static void plan(struct project *p, struct plan *pl)
{
	int ord[MAX_SERVICES], disks = 0, binds = 0, amd64 = 0;
	struct list named = { 0 };

	order(p, ord);
	puts_(&pl->spec, "");
	/* the hosts file: every service's name and aliases */
	for (int i = 0; i < p->n; i++) {
		struct buf h = { 0 };
		puts_(&h, xasprintf("10.90.0.%d\t%s", i + 2, p->s[i].name));
		for (int k = 0; k < p->s[i].aliases.n; k++)
			puts_(&h, xasprintf(" %s", p->s[i].aliases.v[k]));
		if (p->s[i].hostname && strcmp(p->s[i].hostname, p->s[i].name))
			puts_(&h, xasprintf(" %s", p->s[i].hostname));
		field(&pl->spec, "hosts", h.s);
	}
	for (int o = 0; o < p->n; o++) {
		int i = ord[o];
		struct service *s = &p->s[i];
		char *img = image_dir(s->image, s->platform);
		if (!strcmp(image_arch(img), "amd64") && !amd64) {	/* the machine runs QEMU for it */
			amd64 = 1;
			add(&pl->options, "--emulate");
			add(&pl->options, "amd64");
		}
		struct list ep = { 0 }, cmd = { 0 }, env = { 0 };

		field(&pl->spec, "service", s->name);
		field(&pl->spec, "ip", xasprintf("10.90.0.%d", i + 2));
		const char *root = xasprintf("%s_%s_root", p->name, s->name);
		add(&pl->roots, root);
		add(&pl->roots, img);
		add(&pl->options, "-v");
		add(&pl->options, xasprintf("%s:/srv/compose-disks/%s", root, s->name));
		disks++;
		field(&pl->spec, "disk", xasprintf("/srv/compose-disks/%s", s->name));
		const char *iuser = read_line(xasprintf("%s/user", img)), *iwork = read_line(xasprintf("%s/workdir", img));
		if (s->user || (iuser && *iuser))
			field(&pl->spec, "user", s->user ? s->user : iuser);
		if (s->workdir || (iwork && *iwork))
			field(&pl->spec, "workdir", s->workdir ? s->workdir : iwork);
		if (s->hostname)
			field(&pl->spec, "hostname", s->hostname);
		if (s->restart)
			field(&pl->spec, "restart", s->restart);
		const char *sig = s->stop_signal ? s->stop_signal : read_line(xasprintf("%s/stopsignal", img));
		if (sig && *sig)
			field(&pl->spec, "stopsignal", xasprintf("%d", signal_number(sig)));
		field(&pl->spec, "tty", s->tty ? "1" : "0");
		if (s->stop_grace >= 0)
			field(&pl->spec, "stopgrace", xasprintf("%lld", s->stop_grace / 1000000));	/* ms */
		if (s->init)
			field(&pl->spec, "init", "1");
		health_spec(&pl->spec, s, img);
		for (int k = 0; k < s->depends.n; k++)
			if (k < s->conditions.n && strcmp(s->conditions.v[k], "service_started"))
				field(&pl->spec, "wait", xasprintf("%s %s", s->depends.v[k], s->conditions.v[k]));

		FILE *ef = fopen(xasprintf("%s/env", img), "r");
		char line[8192];
		while (ef && fgets(line, sizeof(line), ef)) {
			line[strcspn(line, "\n")] = 0;
			if (strchr(line, '='))
				env_put(&env, strdup(line));
		}
		if (ef)
			fclose(ef);
		for (int k = 0; k < s->env_files.n; k++)
			env_file_into(&env, mac_path(p, s->env_files.v[k]));
		for (int k = 0; k < s->env.n; k++)
			env_put(&env, s->env.v[k]);
		for (int k = 0; k < env.n; k++)
			field(&pl->spec, "env", env.v[k]);

		read_args(xasprintf("%s/entrypoint", img), &ep);
		read_args(xasprintf("%s/cmd", img), &cmd);
		const struct list *e = s->has_entrypoint ? &s->entrypoint : &ep;
		const struct list *c = s->has_command ? &s->command : s->has_entrypoint ? &(struct list){ 0 } : &cmd;
		for (int k = 0; k < e->n; k++)
			field(&pl->spec, "arg", e->v[k]);
		for (int k = 0; k < c->n; k++)
			field(&pl->spec, "arg", c->v[k]);

		for (int k = 0; k < s->volumes.n; k++) {
			char *v = strdup(s->volumes.v[k]), *src = NULL, *dst = v, *mode = NULL;
			char *c1 = strchr(v, ':');
			if (c1) {
				*c1 = 0;
				src = v;
				dst = c1 + 1;
				char *c2 = strchr(dst, ':');
				if (c2) {
					*c2 = 0;
					mode = c2 + 1;
				}
			}
			const char *at;
			if (!src || !*src) {		/* anonymous: one of the project's */
				src = xasprintf("%s_anon%d", s->name, k);
			}
			if (is_path(src)) {
				const char *mac = mac_path(p, src);
				struct stat st;
				if (stat(mac, &st)) {	/* as compose: a folder is made */
					if (mkdir(mac, 0755))
						fail("%s: %s", mac, strerror(errno));
				}
				at = xasprintf("/srv/compose-bind/%d", binds++);
				add(&pl->options, "-v");
				add(&pl->options, xasprintf("%s:%s", mac, at));
			} else {
				const char *vn = volume_name(p, src);
				at = xasprintf("/srv/compose-vol/%s", src);
				int seen = 0;
				for (int q = 0; q < named.n; q++)
					seen |= !strcmp(named.v[q], vn);
				if (!seen) {
					add(&named, vn);
					add(&pl->options, "-v");
					add(&pl->options, xasprintf("%s:%s", vn, at));
					disks++;
				}
			}
			field(&pl->spec, "mount-src", at);
			field(&pl->spec, "mount-dst", dst);
			field(&pl->spec, "mount-ro", mode && strstr(mode, "ro") ? "1" : "0");
		}
		for (int k = 0; k < s->tmpfs.n; k++)
			field(&pl->spec, "tmpfs", s->tmpfs.v[k]);
		for (int k = 0; k < s->ports.n; k++) {
			const char *ip, *proto;
			int hp, cp;
			port_of(s->ports.v[k], &ip, &hp, &cp, &proto);
			field(&pl->spec, "port", xasprintf("%s %d %d", proto, hp, cp));
			add(&pl->options, "-p");
			add(&pl->options, xasprintf("%s%s%d:%d/%s", ip ? ip : "", ip ? ":" : "", hp, hp, proto));
		}
		for (int k = 0; k < s->hosts.n; k++) {	/* extra_hosts: NAME=ADDR or NAME:ADDR */
			char *h = strdup(s->hosts.v[k]), *sep = strpbrk(h, "=:");
			if (sep) {
				*sep = 0;
				field(&pl->spec, "hosts", xasprintf("%s\t%s", sep + 1, h));
			}
		}
	}
	if (disks > 15)
		fail("this project needs %d disks (a root for each service and the named volumes); "
		     "one machine has 15 (decision 0021)", disks);
}

static int remove_one(const char *path, const struct stat *st, int type, struct FTW *ftw)
{
	(void)st; (void)type; (void)ftw;
	return remove(path);
}

/* Has a service a new image since its root was made? */
static int roots_changed(const struct plan *pl)
{
	for (int i = 0; i < pl->roots.n; i += 2) {
		char *was = read_line(xasprintf("%s/volumes/%s/image", home(), pl->roots.v[i]));
		if (was && strcmp(was, pl->roots.v[i + 1]))
			return 1;
	}
	return 0;
}

/* Each service's root: a volume that is a clone of its image's disk. A new
 * image: a new root, as compose makes a new container; the volume keeps its
 * name, which the machine knows it by, and has the new disk (the machine is
 * stopped: up saw to it). */
static void roots(const struct plan *pl)
{
	for (int i = 0; i < pl->roots.n; i += 2) {
		const char *name = pl->roots.v[i], *img = pl->roots.v[i + 1];
		char *dir = xasprintf("%s/volumes/%s", home(), name), *mark = xasprintf("%s/image", dir);
		char *was = read_line(mark), *old = NULL;
		if (was && !strcmp(was, img))
			continue;
		if (was) {
			old = xasprintf("%s/volumes/.old-%s-%d", home(), name, (int)getpid());
			if (rename(dir, old))
				fail("%s: %s", dir, strerror(errno));
		}
		mkdir(xasprintf("%s/volumes", home()), 0755);
		char *tmp = xasprintf("%s/volumes/.new-%s", home(), name);
		mkdir(tmp, 0700);
		char *disk = xasprintf("%s/disk.ext4", tmp);
		unlink(disk);
		int is_ready = ready_clone(img, disk);
		struct stat st;
		if (!is_ready && clonefile(xasprintf("%s/rootfs.ext4", img), disk, 0))
			fail("%s: %s", disk, strerror(errno));
		if (chmod(disk, 0600) || stat(disk, &st))
			fail("%s: %s", disk, strerror(errno));
		if (!is_ready) {
			prepare_disk("--writable", disk);
			ready_keep(img, disk);
		}
		ready_own(img, disk);
		FILE *f = fopen(xasprintf("%s/image", tmp), "w");
		if (!f || fprintf(f, "%s\n", img) < 0 || fclose(f) || rename(tmp, dir))
			fail("%s: %s", dir, strerror(errno));
		if (old)
			nftw(old, remove_one, 16, FTW_DEPTH | FTW_PHYS);
	}
}

/* The machine: made once; its options as the plan says (it starts afresh
 * when they change) */
static void the_machine(const struct project *p, const struct plan *pl)
{
	const char *m = machine(p);
	char *helper = find_file("LINOXS_COMPOSE", "../guest/linoxs-compose");

	if (!env_exists(m)) {
		fprintf(stderr, "linoxs: compose: making the machine %s (once)\n", m);
		if (self(NULL, "environment", "new", m, BASE_IMAGE, NULL) ||
		    self(NULL, "env", "run", "-u", "root", m, "apk", "add", "-q", "iproute2", "nftables", NULL))
			fail("compose: the machine %s could not be made", m);
		FILE *f = fopen(file_of(m, "compose"), "w");
		if (f) {
			fprintf(f, "%s\n", p->dir);
			fclose(f);
		}
	}
	/* the options: those of the plan */
	struct buf want = { 0 };
	puts_(&want, "");
	for (int i = 0; i < pl->options.n; i++)
		puts_(&want, xasprintf("%s\n", pl->options.v[i]));
	char *have = NULL;
	FILE *f = fopen(file_of(m, "options"), "r");
	if (f) {
		struct buf b = { 0 };
		char c[4096];
		size_t n;
		puts_(&b, "");
		while ((n = fread(c, 1, sizeof(c), f)) > 0)
			put(&b, c, n);
		puts_(&b, "");
		fclose(f);
		have = b.s;
	}
	if (!have || strcmp(have, want.s)) {
		if (is_up(m)) {
			quiet = 1;	/* it may be stopping already */
			self(NULL, "env", "stop", m, NULL);
			quiet = 0;
		}
		char *tmp = xasprintf("%s.new", file_of(m, "options"));
		FILE *o = fopen(tmp, "w");
		if (!o || fputs(want.s, o) < 0 || fclose(o) || rename(tmp, file_of(m, "options")))
			fail("%s: %s", m, strerror(errno));
	}
	if (!is_up(m) && self(NULL, "env", "start", m, NULL))
		fail("compose: the machine %s did not start", m);
	if (self(NULL, "env", "cp", helper, xasprintf("%s:%s", m, HELPER), NULL) ||
	    self(NULL, "env", "exec", "-u", "root", m, "chmod", "755", HELPER, NULL))
		fail("compose: %s could not be put into %s", helper, m);
}

static volatile pid_t front;	/* in_machine's program, which ^C reaches */
static void on_int(int sig)
{
	if (front > 0)
		kill(front, sig);
}

static int in_machine(const struct project *p, struct list *words, int tty)
{
	struct list a = { 0 };
	add(&a, xasprintf("%s/linoxs", exe_dir()));
	add(&a, "env");
	add(&a, "exec");
	add(&a, tty ? "-it" : "-i");
	add(&a, "-u");
	add(&a, "root");
	add(&a, machine(p));
	add(&a, HELPER);
	for (int i = 0; i < words->n; i++)
		add(&a, words->v[i]);
	add(&a, NULL);
	fflush(NULL);
	pid_t pid = fork();
	if (pid == 0) {
		execv(a.v[0], (char *const *)a.v);
		_exit(127);
	}
	front = pid;
	int st;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	front = 0;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

/* Is IMAGE in the store? Without fetching it */
static int image_here(const char *image)
{
	pid_t pid = fork();
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		char *helper = xasprintf("%s/linoxs-image", exe_dir());
		execl(helper, helper, "has", image, (char *)NULL);
		_exit(127);
	}
	int st;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 0;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/* Services with build: their image, with linoxs build: always with
 * --build, else if it is not there (decision 0026) */
static int build_images(struct project *p, int always)
{
	for (int i = 0; i < p->n; i++) {
		struct service *s = &p->s[i];
		if (!s->has_build || (!always && image_here(s->image)))
			continue;
		char *ctx = s->build_ctx[0] == '/' ? xasprintf("%s", s->build_ctx) : xasprintf("%s/%s", p->dir, s->build_ctx);
		struct list a = { 0 };
		add(&a, xasprintf("%s/linoxs", exe_dir()));
		add(&a, "build");
		add(&a, "-t");
		add(&a, s->image);
		if (s->build_file) {
			add(&a, "-f");
			add(&a, s->build_file[0] == '/' ? s->build_file : xasprintf("%s/%s", ctx, s->build_file));
		}
		if (s->build_target) {
			add(&a, "--target");
			add(&a, s->build_target);
		}
		for (int k = 0; k < s->build_args.n; k++) {
			add(&a, "--build-arg");
			add(&a, s->build_args.v[k]);
		}
		if (quiet)
			add(&a, "-q");
		add(&a, ctx);
		add(&a, NULL);
		fprintf(stderr, " Service %s  Building\n", s->name);
		fflush(NULL);
		pid_t pid = fork();
		if (pid == 0) {
			if (quiet) {
				int null = open("/dev/null", O_WRONLY);
				dup2(null, 1);
			}
			execv(a.v[0], (char *const *)a.v);
			_exit(127);
		}
		int st;
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
		if (!WIFEXITED(st) || WEXITSTATUS(st)) {
			fprintf(stderr, "linoxs: compose: service %s: its image did not build\n", s->name);
			return 1;
		}
		fprintf(stderr, " Service %s  Built\n", s->name);
	}
	return 0;
}

static int up(struct project *p, int argc, char **argv)
{
	int detach = 0, rebuild = 0;
	struct list chosen = { 0 };
	for (int i = 0; i < argc; i++) {
		if (!strcmp(argv[i], "-d") || !strcmp(argv[i], "--detach"))
			detach = 1;
		else if (!strcmp(argv[i], "--build"))
			rebuild = 1;
		else if (argv[i][0] == '-')
			fail("compose up %s: not an option here (-d, --build)", argv[i]);
		else
			add(&chosen, argv[i]);
	}
	if (build_images(p, rebuild))
		return 1;
	struct plan pl = { 0 };
	plan(p, &pl);
	if (roots_changed(&pl) && is_up(machine(p))) {
		fprintf(stderr, " Project %s  Recreating: a service has a new image\n", p->name);
		if (self(NULL, "env", "stop", machine(p), NULL))	/* its services first */
			fail("compose: the machine %s did not stop", machine(p));
	}
	roots(&pl);
	the_machine(p, &pl);
	if (self(pl.spec.s, "env", "exec", "-i", "-u", "root", machine(p), "sh", "-c",
		 "mkdir -p /srv/compose && cat > /srv/compose/spec", NULL))
		fail("compose: the spec could not be written");
	struct list w = { 0 };
	add(&w, "up");
	for (int i = 0; i < chosen.n; i++)
		add(&w, chosen.v[i]);
	int st = in_machine(p, &w, 0);
	if (st || detach) {
		if (!st)
			for (int i = 0; i < p->n; i++)
				fprintf(stderr, " Service %s  Started\n", p->s[i].name);
		return st;
	}
	/* in front: their output until ^C, then they stop (as compose) */
	struct sigaction sa = { .sa_handler = on_int };
	sigaction(SIGINT, &sa, NULL);
	struct list lw = { 0 };
	add(&lw, "logs");
	add(&lw, "-f");
	in_machine(p, &lw, 0);
	fprintf(stderr, "Gracefully stopping... (press Ctrl+C again to force)\n");
	sa.sa_handler = SIG_DFL;
	sigaction(SIGINT, &sa, NULL);
	struct list sw = { 0 };
	add(&sw, "stop");
	return in_machine(p, &sw, 0);
}

int compose_run(struct project *p, int argc, char **argv)
{
	const char *w = argv[0], *m = machine(p);
	struct list rest = { 0 };

	for (int i = 1; i < argc; i++)
		add(&rest, argv[i]);
	if (!strcmp(w, "up"))
		return up(p, argc - 1, argv + 1);
	if (!strcmp(w, "build")) {
		if (rest.n)
			fail("compose build: services or options are not taken here; it builds all with build:");
		return build_images(p, 1);
	}
	if (!env_exists(m))
		fail("compose: project %s has not been brought up here (linoxs compose up)", p->name);
	if (!strcmp(w, "down")) {
		int vols = 0;
		for (int i = 0; i < rest.n; i++)
			if (!strcmp(rest.v[i], "-v") || !strcmp(rest.v[i], "--volumes"))
				vols = 1;
			else
				fail("compose down %s: not an option here (-v)", rest.v[i]);
		if (is_up(m)) {
			struct list dw = { 0 };
			add(&dw, "down");
			in_machine(p, &dw, 0);
		}
		self(NULL, "env", "rm", "-f", m, NULL);
		for (int i = 0; i < p->n; i++)
			self(NULL, "volume", "rm", xasprintf("%s_%s_root", p->name, p->s[i].name), NULL);
		if (vols) {
			for (int i = 0; i < p->volumes.n; i++)
				if (strcmp(volume_name(p, p->volumes.v[i]), p->volumes.v[i]))	/* not external */
					self(NULL, "volume", "rm", volume_name(p, p->volumes.v[i]), NULL);
			for (int i = 0; i < p->n; i++)
				for (int k = 0; k < p->s[i].volumes.n; k++)
					if (!strchr(p->s[i].volumes.v[k], ':') || p->s[i].volumes.v[k][0] == ':')	/* anonymous */
						self(NULL, "volume", "rm", xasprintf("%s_%s_anon%d", p->name, p->s[i].name, k), NULL);
		}
		fprintf(stderr, " Project %s  Removed\n", p->name);
		return 0;
	}
	if (!strcmp(w, "start") && !is_up(m)) {
		if (self(NULL, "env", "start", m, NULL))
			fail("compose: the machine %s did not start", m);
	}
	if (!is_up(m)) {
		if (!strcmp(w, "ps")) {
			for (int i = 0; i < p->n; i++)
				printf("%-20s stopped\n", p->s[i].name);
			return 0;
		}
		if (!strcmp(w, "stop"))
			return 0;
		if (strcmp(w, "logs"))
			fail("compose: project %s is stopped (linoxs compose up)", p->name);
		if (self(NULL, "env", "start", m, NULL))
			fail("compose: the machine %s did not start", m);
	}
	if (!strcmp(w, "exec")) {
		int tty = isatty(0) && isatty(1), i = 0;
		while (i < rest.n && rest.v[i][0] == '-') {	/* -T: no terminal, as compose */
			if (!strcmp(rest.v[i], "-T"))
				tty = 0;
			else if (strcmp(rest.v[i], "-it") && strcmp(rest.v[i], "-i") && strcmp(rest.v[i], "-t"))
				fail("compose exec %s: not an option here (-T)", rest.v[i]);
			i++;
		}
		if (rest.n - i < 2)
			fail("usage: linoxs compose exec [-T] SERVICE PROGRAM [ARGS...]");
		struct list ew = { 0 };
		add(&ew, "exec");
		for (; i < rest.n; i++)
			add(&ew, rest.v[i]);
		return in_machine(p, &ew, tty);
	}
	if (!strcmp(w, "ps") || !strcmp(w, "logs") || !strcmp(w, "stop") || !strcmp(w, "start") ||
	    !strcmp(w, "restart")) {
		struct list cw = { 0 };
		add(&cw, w);
		for (int i = 0; i < rest.n; i++)
			add(&cw, rest.v[i]);
		int st = in_machine(p, &cw, 0);
		if (!strcmp(w, "stop") && !rest.n)	/* all of them: the machine too */
			self(NULL, "env", "stop", m, NULL);
		return st;
	}
	fail("compose %s: not a command here (up, down, ps, logs, exec, stop, start, restart, config)", w);
}

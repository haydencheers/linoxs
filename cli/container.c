// SPDX-License-Identifier: GPL-2.0
/*
 * docker's words for containers (decision 0012). A container is an
 * environment (env.c) with a main program, which the environment's keeper
 * runs. `ps` and `container prune` know only containers; start, stop, rm,
 * exec and shell take both.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/event.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "env.h"

/* ---- names ---- */

struct con {
	const char *name;
	char id[65];
	long long created;
	struct state st;
	int up;
};

static int by_age(const void *a, const void *b)
{
	const struct con *x = a, *y = b;

	return x->created < y->created ? 1 : x->created > y->created ? -1 : strcmp(x->name, y->name);
}

/* All containers, newest first. */
static struct con *containers(int *n)
{
	struct con *c = NULL;
	struct dirent *e;

	sweep();
	DIR *d = opendir(xasprintf("%s/envs", home()));
	*n = 0;
	while (d && (e = readdir(d))) {
		struct con x = { 0 };
		FILE *f = env_exists(e->d_name) ? fopen(file_of(e->d_name, "id"), "r") : NULL;

		if (!f)
			continue;
		int got = fscanf(f, "%64[0-9a-f] %lld", x.id, &x.created);
		fclose(f);
		if (got < 1)
			continue;
		x.name = strdup(e->d_name);
		x.up = is_up(x.name);		/* before its state */
		x.st = get_state(x.name);
		c = realloc(c, (size_t)(*n + 1) * sizeof(*c));
		if (!c)
			fail("out of memory");
		c[(*n)++] = x;
	}
	if (d)
		closedir(d);
	if (*n)
		qsort(c, (size_t)*n, sizeof(*c), by_age);
	return c;
}

/* `linoxs environment VERB` is running: names are environments', not
 * containers' (decision 0028) */
int env_words;

static const char *thing(void)
{
	return env_words ? "environment" : "container";
}
static const char *word_now = "";

/* A name, or the start of a container's ID, of either kind; or NULL. */
const char *find_any(const char *w)
{
	const char *name = NULL;
	int n;

	if (env_exists(w))
		return w;
	if (!*w || strspn(w, "0123456789abcdef") != strlen(w))
		return NULL;
	struct con *c = containers(&n);
	for (int i = 0; i < n; i++)
		if (!strncmp(c[i].id, w, strlen(w))) {
			if (name)
				fail("%s: several containers' IDs start so", w);
			name = c[i].name;
		}
	return name;
}

/* NAME must be the kind that the command is for */
static void right_kind(const char *name)
{
	int con = is_container(name);

	if (env_words && con)
		fail("%s is a container: linoxs %s %s", name, word_now, name);
	if (!env_words && !con)
		fail("%s is an environment: linoxs env %s %s", name, word_now, name);
}

/* The container that W means, or after `env` the environment; or NULL. */
const char *find_con(const char *w)
{
	const char *n = find_any(w);

	if (n)
		right_kind(n);
	return n;
}

const char *must_find(const char *w)
{
	const char *n = find_con(w);

	if (!n)
		fail("no such %s: %s (see linoxs ps -a, linoxs env ls)", thing(), w);
	return n;
}

static char *new_name(void)
{
	static const char *const how[] = { "amber", "brave", "bright", "brisk", "calm", "clever",
		"cosy", "crisp", "eager", "fair", "gentle", "golden", "happy", "hardy", "jolly",
		"keen", "kind", "lively", "lucky", "mellow", "merry", "neat", "nimble", "patient",
		"plucky", "proud", "quick", "quiet", "silver", "steady", "sunny", "swift", "tidy",
		"vivid", "warm", "wise" };
	static const char *const what[] = { "badger", "beaver", "bison", "crane", "dolphin",
		"falcon", "finch", "fox", "gecko", "heron", "ibis", "jackal", "kestrel", "koala",
		"lark", "lemur", "lynx", "marten", "mole", "narwhal", "newt", "osprey", "otter",
		"owl", "panda", "penguin", "puffin", "quail", "raven", "robin", "seal", "stoat",
		"swan", "tern", "walrus", "wombat", "wren", "yak" };
	char *s;

	for (int i = 0; ; i++) {
		s = xasprintf("%s_%s", how[arc4random_uniform(sizeof(how) / sizeof(*how))],
			      what[arc4random_uniform(sizeof(what) / sizeof(*what))]);
		if (i > 20)
			s = xasprintf("%s%u", s, arc4random_uniform(1000000));
		if (!env_exists(s))
			return s;
	}
}

/* ---- signals: Linux's numbers, not the Mac's ---- */

int signal_number(const char *s)
{
	static const char *const names[] = { NULL, "HUP", "INT", "QUIT", "ILL", "TRAP", "ABRT",
		"BUS", "FPE", "KILL", "USR1", "SEGV", "USR2", "PIPE", "ALRM", "TERM", "STKFLT",
		"CHLD", "CONT", "STOP", "TSTP", "TTIN", "TTOU", "URG", "XCPU", "XFSZ", "VTALRM",
		"PROF", "WINCH", "IO", "PWR", "SYS" };
	const char *n = strncasecmp(s, "SIG", 3) ? s : s + 3;
	char *end;
	long v = strtol(s, &end, 10);

	if (*s && !*end && v >= 1 && v <= 64)
		return (int)v;
	for (int i = 1; i < 32; i++)
		if (!strcasecmp(n, names[i]))
			return i;
	if (!strncasecmp(n, "RTMIN", 5)) {
		v = n[5] ? strtol(n + 5, &end, 10) : 0;
		if ((!n[5] || (n[5] == '+' && !*end)) && v >= 0 && v <= 30)
			return 34 + (int)v;
	}
	if (!strncasecmp(n, "RTMAX", 5)) {
		v = n[5] ? strtol(n + 5, &end, 10) : 0;
		if ((!n[5] || (n[5] == '-' && !*end)) && v <= 0 && v >= -30)
			return 64 + (int)v;
	}
	fail("%s: no such signal", s);
}

int stop_seconds(const char *s)
{
	char *end;
	long v = strtol(s, &end, 10);

	if (!*s || *end || v < -1 || v > 1000000)
		fail("%s: want a number of seconds, or -1 for no limit", s);
	return (int)v;
}

/* How to stop NAME: the command's options, else the container's, else the
 * image's signal, else SIGTERM and 10 seconds. */
static struct ses_stop stop_how(const char *name, const char *sig, const char *secs, uint32_t *grace)
{
	struct opts o = { 0 };
	struct ses_stop how = { 0 };
	const char *img = read_line(file_of(name, "stopsignal"));
	int t;

	if (!is_container(name)) {	/* its init asks every program to end */
		*grace = !secs ? 0 : (t = stop_seconds(secs)) < 0 ? SES_FOREVER : (uint32_t)t + 1;
		return how;
	}
	saved_options(name, &o);
	how.signal = signal_number(sig ? sig : o.stop_signal ? o.stop_signal : img ? img : "TERM");
	t = secs || o.stop_timeout ? stop_seconds(secs ? secs : o.stop_timeout) : 10;
	*grace = t < 0 ? SES_FOREVER : (uint32_t)t + 1;
	return how;
}

/* ---- options of these words: anywhere on the line, as docker's ---- */

struct list word_options(int argc, char **argv, const struct word_opt *t, const char *use)
{
	struct list w = { 0 };

	for (int i = 0; i < argc; i++) {
		const char *a = argv[i], *v = NULL;
		int k;

		if (!strcmp(a, "--")) {
			while (++i < argc)
				add(&w, argv[i]);
			break;
		}
		if (a[0] != '-' || !a[1]) {
			add(&w, a);
			continue;
		}
		for (const char *c = a + 1; *c; c++) {
			int is_long = a[1] == '-';
			size_t n = strcspn(a + 2, "=");

			for (k = 0; t && t[k].name; k++)
				if (is_long ? strlen(t[k].name) == n && !strncmp(a + 2, t[k].name, n) :
				    t[k].letter == *c)
					break;
			if (!t || !t[k].name)
				fail("unknown option %s\nusage: linoxs %s", a, use);
			v = is_long ? a[2 + n] ? a + 3 + n : NULL : c[1] == '=' ? c + 2 : c[1] ? c + 1 : NULL;
			if (t[k].flag) {
				if (is_long && v && strcmp(v, "true") && strcmp(v, "false"))
					fail("%s: want true or false", a);
				*t[k].flag = !(is_long && v && !strcmp(v, "false"));
				if (is_long)
					break;
				continue;
			}
			if (!v) {
				if (++i >= argc)
					fail("%s needs a value", a);
				v = argv[i];
			}
			if (t[k].list)
				add(t[k].list, v);
			else
				*t[k].val = v;
			break;
		}
	}
	return w;
}

static struct list names(int argc, char **argv, const struct word_opt *t, const char *use)
{
	struct list w = word_options(argc, argv, t, use);

	if (!w.n)
		fail("usage: linoxs %s", use);
	return w;
}

/* ---- run, create, start, attach ---- */

/* Our descriptor of NAME's lock, to wait with until all of it has ended,
 * also when its directory has gone. */
int watch_end(const char *name)
{
	return open(file_of(name, "lock"), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
}

void wait_end(int l)
{
	for (int i = 0; l >= 0 && flock(l, LOCK_SH | LOCK_NB) && i < 500; i++)
		usleep(10000);
	if (l >= 0)
		close(l);
}

/* Start its main program and leave it running. Returns 0, or its status if
 * it could not be run; it has said why. */
static int start_quiet(const char *name)
{
	struct opts o = { 0 };
	struct buf req = { 0 }, b = { 0 };
	struct ses_frame f;
	int started, l = watch_end(name);

	saved_options(name, &o);
	build_request(name, &o, o.tty, 0, NULL, &req);
	stopped_by_hand(name, 0);
	while (1) {
		int s = reach(name, &o, &started), any = 0;

		put_frame(&b, 0, S_MAIN, SES_QUIET | (o.tty ? SES_TTY | SES_TTY_ERR : 0) |
			  (o.interactive ? SES_HOLD_IN : 0), req.s, req.len);
		send_all(s, &b);
		while (recv(s, &f, sizeof(f), MSG_WAITALL) == sizeof(f) && f.len <= SES_MAX) {
			char *p = malloc(f.len + 1);

			any = 1;
			if (!p || (f.len && recv(s, p, f.len, MSG_WAITALL) != (ssize_t)f.len))
				break;
			if (f.type == S_DATA || f.type == S_FAIL)
				fwrite(p, 1, f.len, stderr);
			free(p);
			if (f.type == S_STARTED && !f.arg) {
				close(s);
				if (l >= 0)
					close(l);
				return 0;
			}
			if (f.type == S_EXIT || f.type == S_FAIL) {
				close(s);
				wait_end(l);
				return f.type == S_FAIL ? 125 : f.arg ? (int)f.arg : 125;
			}
		}
		close(s);
		if (any)
			fail("%s stopped while starting", name);
		usleep(20000);	/* it was just stopping, or only there for cp: start it afresh */
		if (!env_exists(name))
			fail("no such %s: %s", thing(), name);
	}
}

/* Run its main program (or, NEW 0, join it) and stay until it ends. */
static int start_attached(const char *name, int new, int input)
{
	struct opts o = { 0 };
	struct buf req = { 0 };
	int started, st, l = watch_end(name);

	saved_options(name, &o);
	if (new)
		build_request(name, &o, o.tty, 0, NULL, &req);
	uint32_t flags = o.tty ? SES_TTY | (isatty(2) || !isatty(1) ? SES_TTY_ERR : 0) : 0;
	do {
		int s = reach(name, new ? &o : NULL, &started);
		if (s < 0)
			fail("container %s is not running", name);
		st = attend(s, &req, S_MAIN, flags, input);
		close(s);
		if (st < 0)
			usleep(20000);
	} while (st < 0 && env_exists(name));
	if (st < 0)
		fail("no such %s: %s", thing(), name);
	/* Over, or the keys to leave it were pressed. */
	if (get_state(name).finished || !env_exists(name))
		wait_end(l);
	return st;
}

/* The container for docker run and create; its name. */
static const char *make(struct opts *o, int argc, char **argv)
{
	struct list ep = { 0 }, cmd = { 0 };
	const char *name = o->name ? o->name : new_name();

	if (o->root || o->disk)
		fail("--root and --disk are not for containers");
	if (o->systemd)
		fail("--init systemd is for environments: linoxs environment new NAME IMAGE --init systemd");
	if (o->mac_files)
		fail("--mac-files is for environments: linoxs environment new NAME IMAGE --mac-files; "
		     "for a container, -v the folders it needs");
	env_free_name(name);
	if (o->cidfile && !access(o->cidfile, F_OK))
		fail("--cidfile %s: it exists already", o->cidfile);
	for (int i = 0; i < argc; i++)
		add(&cmd, argv[i]);
	if (o->entrypoint && *o->entrypoint)
		add(&ep, o->entrypoint);
	env_make(name, o, 1, o->entrypoint ? &ep : NULL, o->entrypoint || argc ? &cmd : NULL);
	if (o->cidfile) {
		FILE *f = fopen(o->cidfile, "w");
		if (!f || fputs(read_line(file_of(name, "id")), f) < 0 || fclose(f))
			fail("%s: %s", o->cidfile, strerror(errno));
	}
	return name;
}

int container_create(struct opts *o, int argc, char **argv)
{
	fail_status = 1;
	if (o->detach)
		fail("--detach is for run");
	if (!o->image) {
		if (!argc)
			fail("usage: linoxs create [--name NAME] [OPTIONS] IMAGE [PROGRAM [ARGS...]]\n"
			     "   (an environment is linoxs environment new NAME IMAGE)");
		o->image = *argv++;
		argc--;
	}
	puts(read_line(file_of(make(o, argc, argv), "id")));
	return 0;
}

int container_run(struct opts *o, int argc, char **argv)
{
	/* As for a one-off run: a terminal if we have one, and our input. */
	if (o->attach && o->detach)
		fail("Conflicting options: -a and -d");
	if (!o->detach && isatty(0) && isatty(1) && (!o->attach || (o->attach & 1)))
		o->tty = 1;
	const char *name = make(o, argc, argv);
	attach_mask = o->attach;
	if (!o->detach)
		return start_attached(name, 1, 1);

	const char *id = read_line(file_of(name, "id"));	/* with --rm it may be gone soon */
	int st = start_quiet(name);
	puts(id);
	return st;
}

static int start(int argc, char **argv)
{
	int attach = 0, in = 0, bad = 0, ours = 0;
	const struct word_opt t[] = { { "attach", 'a', &attach, 0, 0 }, { "interactive", 'i', &in, 0, 0 },
		{ "detach-keys", 0, 0, &detach_with, 0 }, { 0 } };
	struct opts o = { 0 };

	/* An environment: one NAME, and options for this start */
	for (int i = 0; i < argc; i++)
		ours |= env_exists(argv[i]) && !is_container(argv[i]);
	if (ours && !env_words)
		for (int i = 0; i < argc; i++)
			if (env_exists(argv[i]) && !is_container(argv[i]))
				right_kind(argv[i]);
	int n = ours ? parse(&o, argc, argv) : 0;
	if (ours && (n || argc > 1) && n < argc && env_exists(argv[n]) && !is_container(argv[n]) &&
	    (n == argc - 1 || argv[n + 1][0] == '-')) {
		struct list rest = { 0 };
		for (int i = 0; i < argc; i++)
			if (i != n)
				add(&rest, argv[i]);
		if (parse(&o, rest.n, (char **)rest.v) != rest.n)
			fail("usage: linoxs env start [OPTIONS] NAME");
		env_start_keep(argv[n], rest.n, (char **)rest.v);
		return 0;
	}

	struct list w = names(argc, argv, t, "start [-a] [-i] [--detach-keys KEYS] NAME...");
	check_detach_keys(detach_with);
	if ((attach || in) && w.n > 1)
		fail("only one container can be attached to");
	for (int i = 0; i < w.n; i++) {
		const char *name = find_con(w.v[i]);
		if (!name) {
			fprintf(stderr, "linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad = 1;
		} else if (is_paused(name)) {
			fprintf(stderr, "linoxs: %s is paused: linoxs unpause %s\n", name, name);
			bad = 1;
		} else if (!is_container(name)) {
			if (attach || in)
				fail("%s is an environment, with no main program to attach to", name);
			env_start_keep(name, 0, NULL);
		} else if (attach || in) {
			return start_attached(name, 1, in);
		} else if (start_quiet(name)) {
			bad = 1;
		} else {
			puts(w.v[i]);
		}
	}
	return bad;
}

static int attach(int argc, char **argv)
{
	int no_in = 0;
	const struct word_opt t[] = { { "no-stdin", 0, &no_in, 0, 0 }, { "detach-keys", 0, 0, &detach_with, 0 }, { 0 } };
	struct list w = names(argc, argv, t, "attach [--no-stdin] [--detach-keys KEYS] NAME");
	struct opts o = { 0 };
	check_detach_keys(detach_with);
	const char *name = find_any(w.v[0]);

	if (w.n > 1)
		fail("usage: linoxs attach [--no-stdin] [--detach-keys KEYS] NAME");
	if (!name || !is_container(name) || !is_up(name))
		fail("container %s is not running", w.v[0]);
	saved_options(name, &o);
	return start_attached(name, 0, !no_in && (o.interactive || o.tty));
}

static int exec(int argc, char **argv)
{
	struct opts o = { 0 }, all = { 0 };
	struct buf req = { 0 };
	int n = parse(&o, argc, argv), started;

	if (argc - n < 2)
		fail("usage: linoxs exec [-it] [-d] [-e NAME=VALUE] [-u USER] [-w DIR] NAME PROGRAM [ARGS...]");
	if (o.vols.n || o.ports.n || o.hosts.n || o.set.n || o.mem || o.cpus || o.root || o.image ||
	    o.disk || o.size || o.hostname || o.name || o.cidfile || o.entrypoint || o.rm || o.no_net ||
	    o.stop_signal || o.stop_timeout || o.health.n)
		fail("exec takes only -i, -t, -d, -e, --env-file, -u, -w and --privileged");
	const char *name = must_find(argv[n]);
	if (o.interactive && o.tty && !o.detach && !isatty(0))
		fail("the input device is not a terminal");
	saved_options(name, &all);
	all.entrypoint = NULL;
	parse(&all, n, argv);
	build_request(name, &all, o.tty, argc - n - 1, argv + n + 1, &req);
	int s = reach(name, NULL, &started);
	if (s < 0)
		fail("container %s is not running", name);
	uint32_t flags = o.tty ? SES_TTY | SES_TTY_ERR : 0;
	if (!is_container(name))
		flags |= gpu_flag();
	if (!o.detach) {
		int status = attend(s, &req, S_OPEN, flags, o.interactive);
		apps_follow(name);
		return status;
	}

	struct buf b = { 0 };
	struct ses_frame f;
	put_frame(&b, 0, S_OPEN, flags | SES_QUIET | SES_REPORT, req.s, req.len);
	send_all(s, &b);
	while (recv(s, &f, sizeof(f), MSG_WAITALL) == sizeof(f)) {
		for (uint32_t i = 0; i < f.len; i++) {
			char c;
			if (recv(s, &c, 1, MSG_WAITALL) == 1 && f.type == S_FAIL)
				fputc(c, stderr);
		}
		if (f.type == S_STARTED && !f.arg)
			return 0;
		if (f.type == S_EXIT) {
			fprintf(stderr, "linoxs: %s: %s\n", argv[n + 1],
				f.arg == 127 ? "not found" : "cannot be run");
			return (int)f.arg;
		}
	}
	fail("container %s stopped", name);
}

/* ---- stop, kill, restart, wait, rm, rename, prune ---- */

static int stop(int argc, char **argv)
{
	const char *sig = NULL, *secs = NULL;
	const struct word_opt t[] = { { "signal", 's', 0, &sig, 0 }, { "timeout", 't', 0, &secs, 0 },
		{ "time", 0, 0, &secs, 0 }, { 0 } };
	struct list w = names(argc, argv, t, "stop [-t SECONDS] [-s SIGNAL] NAME...");
	int bad = 0;

	for (int i = 0; i < w.n; i++) {
		const char *name = find_con(w.v[i]);
		uint32_t grace;

		if (!name) {
			fprintf(stderr, "linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad = 1;
			continue;
		}
		struct ses_stop how = stop_how(name, sig, secs, &grace);
		int con = is_container(name), r = env_stop_one(name, grace, how);
		if (r < 0 && !con)
			fprintf(stderr, "linoxs: %s is not running\n", name);
		if (r > 0)
			bad = 1;
		else
			puts(w.v[i]);
	}
	return bad;
}

static int kill_(int argc, char **argv)
{
	const char *sig = "KILL";
	const struct word_opt t[] = { { "signal", 's', 0, &sig, 0 }, { 0 } };
	struct list w = names(argc, argv, t, "kill [-s SIGNAL] NAME...");
	int bad = 0, n = signal_number(sig), started;

	for (int i = 0; i < w.n; i++) {
		const char *name = find_any(w.v[i]);
		int s = name && is_container(name) && is_up(name) ? reach(name, NULL, &started) : -1;
		struct buf b = { 0 };
		char c[256];

		if (s < 0) {
			fprintf(stderr, name && !is_container(name) ?
				"linoxs: %s is an environment: use linoxs env stop\n" : name ?
				"linoxs: %s %s is not running\n" :
				"linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad = 1;
			continue;
		}
		int l = watch_end(name);
		stopped_by_hand(name, 1);	/* --restart: not again by itself, as docker's */
		put_frame(&b, 0, S_SIGNAL, (uint32_t)n, NULL, 0);
		send_all(s, &b);
		if (n == 9) {		/* as docker: it has ended when we return */
			while (read(s, c, sizeof(c)) > 0)
				;
			wait_end(l);
		} else {
			close(l);
		}
		close(s);
		puts(w.v[i]);
	}
	return bad;
}

static int restart(int argc, char **argv)
{
	const char *sig = NULL, *secs = NULL;
	const struct word_opt t[] = { { "signal", 's', 0, &sig, 0 }, { "timeout", 't', 0, &secs, 0 },
		{ "time", 0, 0, &secs, 0 }, { 0 } };
	struct list w = names(argc, argv, t, "restart [-t SECONDS] [-s SIGNAL] NAME...");
	int bad = 0;

	for (int i = 0; i < w.n; i++) {
		const char *name = find_con(w.v[i]);
		uint32_t grace;

		if (!name) {
			fprintf(stderr, "linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad = 1;
			continue;
		}
		struct ses_stop how = stop_how(name, sig, secs, &grace);
		how.keep = 1;
		if (env_stop_one(name, grace, how) > 0) {
			bad = 1;
		} else if (!is_container(name)) {
			env_start_keep(name, 0, NULL);
			puts(w.v[i]);
		} else if (start_quiet(name)) {
			bad = 1;
		} else {
			puts(w.v[i]);
		}
	}
	return bad;
}

static int wait_(int argc, char **argv)
{
	struct list w = names(argc, argv, NULL, "wait NAME...");
	int bad = 0;

	for (int i = 0; i < w.n; i++) {
		const char *name = find_any(w.v[i]);
		struct buf b = { 0 };
		struct ses_frame f;
		int status = -1;

		if (!name || !is_container(name)) {
			fprintf(stderr, "linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad = 1;
			continue;
		}
		/* The state is there from when the program ended, some time
		 * before the container has stopped, or with --rm gone. */
		int s = -1, l = watch_end(name);
		while (is_up(name) && (s = served(name)) < 0) {
			struct state st = get_state(name);
			if (st.finished) {
				status = st.status;
				break;
			}
			usleep(5000);
		}
		if (s >= 0) {
			put_frame(&b, 0, S_WAIT, 0, NULL, 0);
			send_all(s, &b);
			while (recv(s, &f, sizeof(f), MSG_WAITALL) == sizeof(f))
				if (f.type == S_EXIT)
					status = (int)f.arg;
			close(s);
		}
		wait_end(l);
		if (status < 0 && !env_exists(name)) {
			fprintf(stderr, "linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad = 1;
			continue;
		}
		if (status < 0)
			status = get_state(name).status;
		printf("%d\n", status);
		fflush(stdout);
	}
	return bad;
}

/* Delete NAME; FORCE: kill it first. 0, or 1 having said why not. */
static int delete(const char *name, int force)
{
	struct ses_stop kill = { .signal = 9 };

	if (force && env_stop_one(name, 1, kill) > 0)
		return 1;
	if (!env_exists(name))		/* made with --rm */
		return 0;
	int l = lock(name, 1000);
	if (l < 0) {
		fprintf(stderr, "linoxs: %s is running (linoxs %sstop %s first, or rm --force)\n", name,
			is_container(name) ? "" : "env ", name);
		return 1;
	}
	remove_env(name);
	close(l);
	return 0;
}

static int rm(int argc, char **argv)
{
	int force = 0, vols = 0, bad = 0;
	/* --volumes: those without a name, which are in the container here */
	const struct word_opt t[] = { { "force", 'f', &force, 0, 0 }, { "volumes", 'v', &vols, 0, 0 }, { 0 } };
	struct list w = names(argc, argv, t, "rm [-f] NAME...");

	for (int i = 0; i < w.n; i++) {
		const char *name = find_con(w.v[i]);

		if (!name) {
			fprintf(stderr, "linoxs: no such %s: %s\n", thing(), w.v[i]);
			bad |= !force;
		} else if (delete(name, force)) {
			bad = 1;
		} else {
			puts(w.v[i]);
		}
	}
	return bad;
}

static int rename_(int argc, char **argv)
{
	struct list w = names(argc, argv, NULL, "rename NAME NEWNAME");

	if (w.n != 2)
		fail("usage: linoxs rename NAME NEWNAME");
	const char *name = must_find(w.v[0]);
	env_free_name(w.v[1]);
	int l = env_lock(name);
	if (renamex_np(dir_of(name), dir_of(w.v[1]), RENAME_EXCL))
		fail("%s: %s", w.v[1], strerror(errno));
	apps_renamed(name, w.v[1]);
	net_renamed(name, w.v[1]);
	close(l);
	return 0;
}

long long containers_pruned(void)
{
	int n, any = 0;
	long long freed = 0;
	struct con *c = containers(&n);

	for (int i = 0; i < n; i++) {
		long long own = own_bytes(file_of(c[i].name, "disk.ext4"));
		if (c[i].up || delete(c[i].name, 0))
			continue;
		if (!any++)
			puts("Deleted Containers:");
		puts(c[i].id);
		freed += own;
	}
	return freed;
}

static int prune(int argc, char **argv)
{
	int force = 0;
	const struct word_opt t[] = { { "force", 'f', &force, 0, 0 }, { 0 } };

	if (word_options(argc, argv, t, "container prune [-f]").n)
		fail("usage: linoxs container prune [-f]");
	if (!force) {
		char a[16] = "";
		fputs("This deletes all containers that have stopped (not environments made with\n"
		      "linoxs create NAME). Continue? [y/N] ", stdout);
		fflush(stdout);
		if (!fgets(a, sizeof(a), stdin) || (a[0] != 'y' && a[0] != 'Y'))
			return 0;
	}
	printf("Total reclaimed space: %s\n", room_text(containers_pruned()));
	return 0;
}

/* ---- ps, port ---- */

static const char *some(long long n, const char *unit)
{
	return xasprintf("%lld %s%s", n, unit, n == 1 ? "" : "s");
}

/* A time span, in docker's words */
const char *span(long long ms)
{
	long long s = ms / 1000, m = s / 60, h = (s + 1800) / 3600;

	if (s < 1)
		return "Less than a second";
	if (s < 60)
		return some(s, "second");
	if (m == 1)
		return "About a minute";
	if (m < 60)
		return some(m, "minute");
	if (h == 1)
		return "About an hour";
	if (h < 48)
		return some(h, "hour");
	if (h < 24 * 7 * 2)
		return some(h / 24, "day");
	if (h < 24 * 30 * 2)
		return some(h / 24 / 7, "week");
	if (h < 24 * 365 * 2)
		return some(h / 24 / 30, "month");
	return some(h / 24 / 365, "year");
}

static const char *state_word(const struct con *c)
{
	return c->up && c->st.started && !c->st.finished ? is_paused(c->name) ? "paused" : "running" : c->st.started ? "exited" : "created";
}

static const char *status_text(const struct con *c)
{
	const char *w = state_word(c);

	if (*w == 'p')
		return xasprintf("Up %s (Paused)", span(wall_ms() - c->st.started));
	if (*w == 'r') {
		const char *h = health_word(c->name);
		return xasprintf(!h ? "Up %s" : *h == 's' ? "Up %s (health: %s)" : "Up %s (%s)",
				 span(wall_ms() - c->st.started), h);
	}
	if (*w == 'c')
		return "Created";
	if (restart_waiting(c->name))		/* --restart */
		return xasprintf("Restarting (%d) %s ago", c->st.status, span(wall_ms() - c->st.finished));
	if (!c->st.finished)		/* linoxs or the Mac went down with it */
		return "Exited (255)";
	return xasprintf("Exited (%d) %s ago", c->st.status, span(wall_ms() - c->st.finished));
}

static const char *command_text(const char *name, int full)
{
	struct list a = { 0 };
	struct buf b = { 0 }, q = { 0 };
	size_t chars = 0, cut = 0;

	read_args(file_of(name, "entrypoint"), &a);
	read_args(file_of(name, "cmd"), &a);
	puts_(&b, "");
	for (int i = 0; i < a.n; i++)
		puts_(&b, !i ? a.v[i] : xasprintf(strchr(a.v[i], ' ') ? " '%s'" : " %s", a.v[i]));
	for (size_t i = 0; i < b.len; i++)	/* characters, not bytes */
		if ((b.s[i] & 0xc0) != 0x80 && ++chars == 20)
			cut = i;
	if (chars > 20 && !full) {
		b.len = cut;
		puts_(&b, "…");
	}
	puts_(&q, "\"");
	for (size_t i = 0; i < b.len; i++) {
		char c = b.s[i];
		if (c == '\n' || c == '\t' || c == '\r') {
			puts_(&q, c == '\n' ? "\\n" : c == '\t' ? "\\t" : "\\r");
			continue;
		}
		if (c == '"' || c == '\\')
			puts_(&q, "\\");
		put(&q, &c, 1);
	}
	puts_(&q, "\"");
	return q.s;
}

/* Its published ports: "80/tcp" in GUEST, "127.0.0.1:8080" in HOST */
void ports_of(const char *name, struct list *guest, struct list *host)
{
	char g[32], h[128];

	/* -p's, then those that an environment forwards by itself */
	for (int k = 0; k < 2; k++) {
		FILE *f = fopen(file_of(name, k ? "ports-auto" : "ports"), "r");
		while (f && fscanf(f, "%31s %127s", g, h) == 2) {
			add(guest, strdup(g));
			add(host, strdup(h));
		}
		if (f)
			fclose(f);
	}
}

static const char *ports_text(const char *name)
{
	struct list g = { 0 }, h = { 0 };
	struct buf b = { 0 };

	puts_(&b, "");
	ports_of(name, &g, &h);
	for (int i = 0; i < g.n; i++)
		puts_(&b, xasprintf("%s%s->%s", i ? ", " : "", h.v[i], g.v[i]));
	return b.s;
}

static const char *const fields[][2] = {
	{ "ID", "CONTAINER ID" }, { "Image", "IMAGE" }, { "Command", "COMMAND" },
	{ "RunningFor", "CREATED" }, { "Status", "STATUS" }, { "Ports", "PORTS" },
	{ "Names", "NAMES" }, { "State", "STATE" }, { "CreatedAt", "CREATED AT" },
	{ "Labels", "LABELS" }, { 0 },
};

static int by_text(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* All of them, or the value of KEY, or NULL */
static const char *label_of(const char *name, const char *key)
{
	struct opts o = { 0 };
	struct buf b = { 0 };
	const char *v = NULL;

	saved_options(name, &o);
	puts_(&b, "");
	if (o.labels.n)
		qsort(o.labels.v, (size_t)o.labels.n, sizeof(*o.labels.v), by_text);
	for (int i = 0; i < o.labels.n; i++) {
		const char *l = o.labels.v[i];
		size_t n = strcspn(l, "=");

		if (key && strlen(key) == n && !strncmp(l, key, n))
			v = l[n] ? l + n + 1 : "";
		puts_(&b, xasprintf("%s%s%s", i ? "," : "", l, l[n] ? "" : "="));
	}
	return key ? v : b.s;
}

static const char *labels_text(const char *name)
{
	return label_of(name, NULL);
}

static const char *field_of(const void *of, size_t f, int full)
{
	const struct con *c = of;
	time_t t = c->created / 1000;
	char at[64];

	switch (f) {
	case 0: return full ? c->id : xasprintf("%.12s", c->id);
	case 1: return read_line(file_of(c->name, "image"));
	case 2: return command_text(c->name, full);
	case 3: return xasprintf("%s ago", span(wall_ms() - c->created));
	case 4: return status_text(c);
	case 5: return ports_text(c->name);
	case 6: return c->name;
	case 7: return state_word(c);
	case 9: return labels_text(c->name);
	}
	strftime(at, sizeof(at), "%Y-%m-%d %H:%M:%S %z %Z", localtime(&t));
	return strdup(at);
}

/* FORMAT, docker's, with {{.Field}} filled in (env.h) */
char *fill_in(const char *format, const char *const (*heads)[2],
	      const char *(*value)(const void *of, size_t field, int full), const void *of, int full)
{
	struct buf b = { 0 };

	puts_(&b, "");
	for (const char *p = format; *p; p++) {
		if (p[0] == '\\' && (p[1] == 't' || p[1] == 'n')) {
			puts_(&b, *++p == 't' ? "\t" : "\n");
		} else if (p[0] == '{' && p[1] == '{') {
			const char *e = strstr(p, "}}"), *a = p + 2, *z = e;
			size_t f;

			while (e && a < z && isspace((unsigned char)*a))
				a++;
			while (e && z > a && isspace((unsigned char)z[-1]))
				z--;
			for (f = 0; e && heads[f][0]; f++)
				if (*a == '.' && strlen(heads[f][0]) == (size_t)(z - a - 1) &&
				    !strncmp(heads[f][0], a + 1, (size_t)(z - a - 1)))
					break;
			if (!e || !heads[f][0]) {
				struct buf all = { 0 };
				for (f = 0; heads[f][0]; f++)
					puts_(&all, xasprintf("%s{{.%s}}", f ? ", " : "", heads[f][0]));
				fail("--format %s: only fields here, %s", format, all.s);
			}
			const char *v = of ? value(of, f, full) : heads[f][1];
			puts_(&b, v ? v : "");
			p = e + 1;
		} else {
			put(&b, p, 1);
		}
	}
	return b.s;
}

static size_t width(const char *s, size_t n)
{
	size_t w = 0;

	for (size_t i = 0; i < n; i++)
		w += (s[i] & 0xc0) != 0x80;
	return w;
}

/* Lines with tabs, as columns: at least 10 wide, 3 apart, as docker's */
void columns(const struct list *lines)
{
	size_t wide[32] = { 0 };

	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < lines->n; i++) {
			const char *s = lines->v[i];
			for (size_t k = 0; ; k++) {
				size_t n = strcspn(s, "\t"), w = width(s, n);

				if (pass)
					fwrite(s, 1, n, stdout);
				if (!s[n] || k == 31)
					break;
				if (!pass && w + 3 > wide[k])
					wide[k] = w + 3 < 10 ? 10 : w + 3;
				for (; pass && w < wide[k]; w++)
					putchar(' ');
				s += n + 1;
			}
			if (pass)
				putchar('\n');
		}
}

static int ps(int argc, char **argv)
{
	int all = 0, quiet = 0, full = 0, latest = 0, n;
	const char *last = NULL, *format = NULL, *in = NULL;
	struct list filters = { 0 }, lines = { 0 };
	const struct word_opt t[] = { { "all", 'a', &all, 0, 0 }, { "quiet", 'q', &quiet, 0, 0 },
		{ "no-trunc", 0, &full, 0, 0 }, { "latest", 'l', &latest, 0, 0 }, { "last", 'n', 0, &last, 0 },
		{ "format", 0, 0, &format, 0 }, { "filter", 'f', 0, 0, &filters }, { "in", 0, 0, &in, 0 }, { 0 } };
	const char *use = "ps [-a] [-q] [-l] [-n N] [--no-trunc] [-f FILTER] [--format FORMAT] [--in NAME]";

	if (word_options(argc, argv, t, use).n)
		fail("usage: linoxs %s", use);
	if (in) {		/* what runs inside one: inside.c */
		if (latest || last || full || filters.n)
			fail("ps --in takes only -a, -q and --format");
		const char *of = find_any(in);
		if (!of)
			fail("no such container or environment: %s", in);
		return whats_in(of, all, quiet, format);
	}
	struct con *c = containers(&n);
	int most = latest ? 1 : last ? atoi(last) : 0, shown = 0;
	const char *f = quiet ? "{{.ID}}" : format ? format :
		"table {{.ID}}\t{{.Image}}\t{{.Command}}\t{{.RunningFor}}\t{{.Status}}\t{{.Ports}}\t{{.Names}}";
	int table = !strncmp(f, "table ", 6);

	if (table) {
		f += 6;
		add(&lines, fill_in(f, fields, field_of, NULL, 0));
	}
	for (int k = 0; k < filters.n; k++)
		if (!strncmp(filters.v[k], "status=", 7))
			all = 1;
	for (int i = 0; i < n && !(most > 0 && shown == most); i++) {
		int status_asked = 0, status_ok = 0, health_asked = 0, health_ok = 0, ok = 1;

		for (int k = 0; k < filters.n; k++) {
			const char *v = strchr(filters.v[k], '=');
			size_t len = v ? (size_t)(v++ - filters.v[k]) : 0;

			if (len == 4 && !strncmp(filters.v[k], "name", 4)) {
				regex_t re;
				if (regcomp(&re, v, REG_EXTENDED | REG_NOSUB))
					fail("--filter %s: not understood", filters.v[k]);
				ok &= !regexec(&re, c[i].name, 0, NULL, 0);
				regfree(&re);
			} else if (len == 2 && !strncmp(filters.v[k], "id", 2)) {
				ok &= !strncmp(c[i].id, v, strlen(v));
			} else if (len == 5 && !strncmp(filters.v[k], "label", 5)) {
				size_t w = strcspn(v, "=");
				const char *has = label_of(c[i].name, strndup(v, w));
				ok &= has && (!v[w] || !strcmp(has, v + w + 1));
			} else if (len == 6 && !strncmp(filters.v[k], "status", 6)) {
				status_asked = 1;
				status_ok |= !strcmp(state_word(&c[i]), v);
			} else if (len == 6 && !strncmp(filters.v[k], "health", 6)) {
				const char *h = health_word(c[i].name);
				if (strcmp(v, "starting") && strcmp(v, "healthy") && strcmp(v, "unhealthy") && strcmp(v, "none"))
					fail("--filter %s: want starting, healthy, unhealthy or none", filters.v[k]);
				health_asked = 1;
				health_ok |= !strcmp(h ? h : "none", v);
			} else {
				fail("--filter %s: only name=, id=, status=, health= and label= here", filters.v[k]);
			}
		}
		if (!ok || (status_asked && !status_ok) || (health_asked && !health_ok) ||
		    (!all && !most && strcmp(state_word(&c[i]), "running") && strcmp(state_word(&c[i]), "paused")))
			continue;
		add(&lines, fill_in(f, fields, field_of, &c[i], full));
		shown++;
	}
	if (table)
		columns(&lines);
	else
		for (int i = 0; i < lines.n; i++)
			puts(lines.v[i]);
	return 0;
}

static int port(int argc, char **argv)
{
	struct list w = names(argc, argv, NULL, "port NAME [PORT[/tcp|/udp]]"), g = { 0 }, h = { 0 };
	const char *name = must_find(w.v[0]), *want = w.n > 1 ? w.v[1] : NULL;
	int found = 0;

	if (w.n > 2)
		fail("usage: linoxs port NAME [PORT[/tcp|/udp]]");
	if (want && !strchr(want, '/'))
		want = xasprintf("%s/tcp", want);
	ports_of(name, &g, &h);
	for (int i = 0; i < g.n; i++) {
		if (want && strcmp(want, g.v[i]))
			continue;
		found = 1;
		if (want)
			puts(h.v[i]);
		else
			printf("%s -> %s\n", g.v[i], h.v[i]);
	}
	if (want && !found)
		fail("no public port %s published for %s", want, name);
	return 0;
}

/* ---- logs ---- */

struct reader {
	int fd;
	long long skip;		/* lines not to show */
	long long seen;		/* lines so far, in all its files */
	long long since, until;	/* ms; 0: any time */
	int details;
	int times, inside[3], shown[3];
};

/* Show what has come since: how many lines began in it. SHOW 0: only count. */
static long long read_output(struct reader *r, int show)
{
	static char b[65536];
	struct out_head h;
	long long lines = 0;

	while (1) {
		off_t at = lseek(r->fd, 0, SEEK_CUR);
		ssize_t n = read(r->fd, &h, sizeof(h));

		if (n != sizeof(h) || h.len > sizeof(b) || h.stream > 2 ||
		    read(r->fd, b, h.len) != (ssize_t)h.len) {
			lseek(r->fd, at, SEEK_SET);	/* the rest is still to come */
			return lines;
		}
		FILE *to = h.stream == 2 ? stderr : stdout;
		for (char *p = b, *end = b + h.len; p < end; ) {
			char *nl = memchr(p, '\n', (size_t)(end - p)), *e = nl ? nl + 1 : end;

			if (!r->inside[h.stream]) {
				r->inside[h.stream] = 1;
				lines++;
				r->shown[h.stream] = (r->seen++ >= r->skip || show > 1) &&
					h.ms >= r->since && (!r->until || h.ms <= r->until);
				if (show && r->shown[h.stream] && r->times) {
					time_t t = h.ms / 1000;
					char s[32];
					strftime(s, sizeof(s), "%Y-%m-%dT%H:%M:%S", gmtime(&t));
					fprintf(to, "%s.%03d000000Z ", s, (int)(h.ms % 1000));
				}
				if (show && r->shown[h.stream] && r->details)
					putc(' ', to);	/* what a log driver adds: nothing here */
			}
			if (show && r->shown[h.stream])
				fwrite(p, 1, (size_t)(e - p), to);
			if (nl)
				r->inside[h.stream] = 0;
			p = e;
		}
		if (show)
			fflush(to);	/* keeps the order of the two */
	}
}

/*
 * A point in time as docker takes it, in ms: how long ago ("1h30m", "1.5s"), a
 * date or date and time, of the Mac's time zone unless it names one, or seconds
 * since 1970.
 */
static long long point_in_time(const char *s, const char *option)
{
	static const struct { const char *name; double ms; } units[] = { { "ns", 1e-6 }, { "us", 1e-3 }, { "µs", 1e-3 },
		{ "ms", 1 }, { "h", 3600e3 }, { "m", 60e3 }, { "s", 1e3 } };
	static const char *const forms[] = { "%Y-%m-%dT%H:%M:%S", "%Y-%m-%dT%H:%M", "%Y-%m-%dT%H", "%Y-%m-%d" };
	const char *p = s;
	double ms = 0, v, sign = 1;
	char *e;

	if (*p == '-' || *p == '+')
		sign = *p++ == '-' ? -1 : 1;
	while (isdigit((unsigned char)*p) || *p == '.') {
		size_t u, n = sizeof(units) / sizeof(*units);
		v = strtod(p, &e);
		for (u = 0; u < n && strncmp(e, units[u].name, strlen(units[u].name)); u++)
			;
		if (u == n)
			break;
		ms += v * units[u].ms;
		p = e + strlen(units[u].name);
		if (!*p)
			return wall_ms() - (long long)(sign * ms);
	}
	for (size_t i = 0; i < sizeof(forms) / sizeof(*forms); i++) {
		struct tm tm = { .tm_isdst = -1 };
		int h = 0, m = 0, n = 0;
		const char *r = strptime(s, forms[i], &tm);

		if (!r)
			continue;
		ms = 0;
		if (*r == '.' && !i) {
			ms = strtod(r, &e) * 1000;
			r = e;
		}
		if (!*r)
			return mktime(&tm) * 1000LL + (long long)ms;
		if (!strcmp(r, "Z"))
			return timegm(&tm) * 1000LL + (long long)ms;
		if ((*r == '+' || *r == '-') && sscanf(r + 1, "%2d:%2d%n", &h, &m, &n) == 2 && !r[1 + n])
			return (timegm(&tm) - (*r == '-' ? -1 : 1) * (h * 3600 + m * 60)) * 1000LL + (long long)ms;
	}
	v = strtod(s, &e);
	if (!*s || *e || !isdigit((unsigned char)*s))
		fail("--%s %s: want a time (2026-12-20T17:00:00), or how long ago (10m)", option, s);
	return (long long)(v * 1000);
}

static int logs(int argc, char **argv)
{
	int follow = 0, times = 0;
	const char *tail = NULL, *since = NULL, *until = NULL;
	int details = 0;
	const struct word_opt t[] = { { "since", 0, 0, &since, 0 }, { "until", 0, 0, &until, 0 },
		{ "details", 0, &details, 0, 0 }, { "follow", 'f', &follow, 0, 0 }, { "timestamps", 't', &times, 0, 0 },
		{ "tail", 'n', 0, &tail, 0 }, { 0 } };
	const char *use = "logs [-f] [-t] [-n LINES] [--since TIME] [--until TIME] NAME";
	struct list w = names(argc, argv, t, use);

	if (w.n != 1)
		fail("usage: linoxs %s", use);
	const char *name = find_any(w.v[0]);
	if (!name)
		fail("no such container: %s (see linoxs ps -a)", w.v[0]);
	if (!is_container(name))
		fail("%s is an environment: its programs' output went to whoever started them", name);
	struct opts o = { 0 };
	int none, files;
	long long max;
	saved_options(name, &o);
	log_config(&o, &none, &max, &files);
	if (none)
		fail("%s: its --log-driver is none, so nothing was kept", name);
	struct reader r = { .times = times, .details = details };
	r.since = since && *since ? point_in_time(since, "since") : 0;
	r.until = until && *until ? point_in_time(until, "until") : 0;
	char *path = file_of(name, "output");
	/* --log-opt max-file: the older files first, oldest first */
	int old[64], nold = 0;
	for (int i = files - 1 < 64 ? files - 1 : 64; i >= 1; i--) {
		int fd = open(xasprintf("%s.%d", path, i), O_RDONLY);
		if (fd >= 0)
			old[nold++] = fd;
	}
	/* Exists from the start, so that it can be followed */
	r.fd = open(path, O_RDONLY | (follow ? O_CREAT : 0), 0600);
	if (r.fd < 0 && !nold)
		return 0;
	if (tail && strcmp(tail, "all") && atoll(tail) >= 0) {
		struct reader count = { .fd = -1 };
		long long all = 0;

		for (int i = 0; i < nold; i++) {
			count.fd = old[i];
			all += read_output(&count, 0);
			lseek(old[i], 0, SEEK_SET);
		}
		count.fd = r.fd;
		if (r.fd >= 0)
			all += read_output(&count, 0);
		if (r.fd >= 0)
			lseek(r.fd, 0, SEEK_SET);
		r.skip = all > atoll(tail) ? all - atoll(tail) : 0;
	}
	int here = r.fd;
	for (int i = 0; i < nold; i++) {
		r.fd = old[i];
		read_output(&r, 1);
		close(old[i]);
	}
	r.fd = here;
	if (r.fd < 0)
		return 0;
	/* Whether it runs, before the last look at what it wrote. A container
	 * that has been deleted keeps our file. */
	int l = watch_end(name), kq = kqueue();
	struct kevent ev;
	EV_SET(&ev, r.fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_EXTEND | NOTE_DELETE, 0, NULL);
	kevent(kq, &ev, 1, NULL, 0, NULL);
	for (int first = 1; ; first = 0) {
		int up = follow && l >= 0 && flock(l, LOCK_SH | LOCK_NB);

		if (follow && !up && l >= 0)
			flock(l, LOCK_UN);
		read_output(&r, first ? 1 : 2);
		struct stat now, was;
		if (follow && !fstat(r.fd, &was) && !stat(path, &now) && now.st_ino != was.st_ino) {
			/* it was full and moved away: on with the new one */
			read_output(&r, 2);
			int fd = open(path, O_RDONLY);
			if (fd >= 0) {
				close(r.fd);
				r.fd = fd;
				EV_SET(&ev, r.fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_WRITE | NOTE_EXTEND | NOTE_DELETE, 0, NULL);
				kevent(kq, &ev, 1, NULL, 0, NULL);
				continue;
			}
		}
		if (!up || (r.until && wall_ms() > r.until))
			return 0;
		struct timespec wait = { 0, 250000000 };
		kevent(kq, NULL, 0, &ev, 1, &wait);
	}
}

/* ---- */

int docker_word(int argc, char **argv)
{
	static const struct { const char *word; int (*f)(int, char **); } t[] = {
		{ "start", start }, { "stop", stop }, { "rm", rm }, { "ps", ps }, { "logs", logs },
		{ "exec", exec }, { "attach", attach }, { "kill", kill_ }, { "wait", wait_ },
		{ "restart", restart }, { "cp", container_cp }, { "export", container_export }, { "diff", container_diff },
		{ "images", images_cmd }, { "history", image_history }, { "rmi", image_rm }, { "pull", image_pull },
		 { "top", container_top }, { "stats", container_stats }, { "share", container_share },
		{ "pause", container_pause }, { "unpause", container_unpause }, { "update", container_update }, { "inspect", inspect }, { "rename", rename_ }, { "port", port }, { "prune", prune },
	};

	for (size_t i = 0; i < sizeof(t) / sizeof(*t); i++)
		if (!strcmp(argv[0], t[i].word)) {
			word_now = t[i].word;
			/* one of the other kind among several: refused before
			 * any is touched, not after some */
			static const char *const many[] = { "rm", "start", "stop", "restart",
				"update", "pause", "unpause", "kill" };
			for (size_t m = 0; m < sizeof(many) / sizeof(*many); m++)
				for (int k = 1; !strcmp(word_now, many[m]) && k < argc; k++)
					if (strcmp(word_now, "kill") && env_exists(argv[k]))
						right_kind(argv[k]);
			fail_status = 1;	/* as docker's, other than run */
			setvbuf(stdout, NULL, _IOLBF, 0);
			return t[i].f(argc - 1, argv + 1);
		}
	return -1;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs ps --in NAME: what runs inside a running environment or container,
 * and the memory each takes. The Mac app shows it too.
 *   A Compose project's machine: its services (linoxs-compose ps, there)
 *   Any other: its programs. Processes of one name are one program, as a
 *   browser or a web server has many.
 * Memory is the processes' own, and their part of what they share (Pss, from
 * init's `programs`, own.c). It includes their program files that are in
 * memory, so it can be more than docker stats says of the same program; what
 * Linux itself takes is in none of them.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "env.h"
#include "json.h"

struct proc { int pid, up; long long bytes; char *command; };

struct item {
	const char *name, *image, *state, *status, *ports, *command;
	int pid;		/* a service's first process; 0: it does not run */
	int processes;
	long long memory;	/* bytes */
};

static const char *const fields[][2] = {
	{ "Names", "NAMES" }, { "Image", "IMAGE" }, { "State", "STATE" }, { "Status", "STATUS" },
	{ "Ports", "PORTS" }, { "Memory", "MEMORY" }, { "Processes", "PROCESSES" }, { "Command", "COMMAND" }, { 0 },
};

static const char *field_of(const void *of, size_t f, int full)
{
	const struct item *c = of;

	switch (f) {
	case 0: return c->name;
	case 1: return c->image;
	case 2: return c->state;
	case 3: return c->status;
	case 4: return c->ports;
	case 5: return c->processes ? room_text(c->memory) : "-";
	case 6: return xasprintf("%d", c->processes);
	}
	return full || strlen(c->command) <= 60 ? c->command : xasprintf("%.59s…", c->command);
}

/* What a program says in NAME: V, or OWN: one of init's own. It has 20 s,
 * whatever happens there. */
static char *ask(const char *name, int own, int n, char **v)
{
	struct buf out = { 0 };
	int p[2], st;
	char b[4096];
	ssize_t got;

	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (!pid) {
		struct opts as = { .user = "0", .workdir = "/" };
		struct buf req = { 0 };
		int started;

		dup2(p[1], 1);
		close(p[0]);
		close(p[1]);
		alarm(20);
		build_request(name, &as, 0, n, v, &req);
		int s = reach(name, NULL, &started);
		_exit(s < 0 ? 125 : attend(s, &req, S_OPEN, own ? SES_OWN : SES_NO_LOGIN, 0));
	}
	close(p[1]);
	puts_(&out, "");
	while ((got = read(p[0], b, sizeof(b))) > 0 || (got < 0 && errno == EINTR))
		if (got > 0)
			put(&out, b, (size_t)got);
	close(p[0]);
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	if (WIFSIGNALED(st))
		fail("%s did not answer", name);
	if (WEXITSTATUS(st))
		fail("%s could not be asked what runs in it", name);
	put(&out, "", 1);
	return out.s;
}

static struct proc *processes(const char *name, int *n)
{
	char *v[] = { "programs" }, *said = ask(name, 1, 1, v), *l;
	struct proc *all = NULL;

	*n = 0;
	while ((l = strsep(&said, "\n"))) {
		struct proc p;
		int at = 0;

		if (sscanf(l, "%d\t%d\t%lld\t%n", &p.pid, &p.up, &p.bytes, &at) != 3 || !at)
			continue;
		p.command = l + at;
		all = realloc(all, (size_t)(*n + 1) * sizeof(*all));
		if (!all)
			fail("out of memory");
		all[(*n)++] = p;
	}
	return all;
}

static struct item *more(struct item *all, int *n, struct item x)
{
	all = realloc(all, (size_t)(*n + 1) * sizeof(*all));
	if (!all)
		fail("out of memory");
	all[(*n)++] = x;
	return all;
}

/* ---- programs ---- */

/* "/usr/bin/python3 x.py": python3; "nginx: worker process": nginx; "-bash" */
static char *short_name(const char *command)
{
	const char *c = command + (*command == '-');
	size_t n = strcspn(c, " ");

	for (size_t i = 0; i < n; i++)
		if (c[i] == '/' && i + 1 < n) {
			c += i + 1;
			n -= i + 1;
			i = (size_t)-1;
		}
	if (n > 1 && c[n - 1] == ':')
		n--;
	return strndup(c, n);
}

static int by_memory(const void *a, const void *b)
{
	const struct item *x = a, *y = b;

	return x->memory < y->memory ? 1 : x->memory > y->memory ? -1 : strcmp(x->name, y->name);
}

static struct item *programs(const char *name, int *n)
{
	struct item *all = NULL;
	int np, k;
	struct proc *p = processes(name, &np);

	*n = 0;
	for (int i = 0; i < np; i++) {
		char *s = short_name(p[i].command);
		for (k = 0; k < *n && strcmp(all[k].name, s); k++)
			;
		if (k == *n)
			all = more(all, n, (struct item){ .name = s, .image = "", .state = "running", .status = "running",
							  .ports = "", .command = p[i].command });
		all[k].processes++;
		all[k].memory += p[i].bytes;
	}
	if (*n)
		qsort(all, (size_t)*n, sizeof(*all), by_memory);
	return all;
}

/* ---- a Compose project's services ---- */

/* The image of a service: its root is a clone of it (compose-run.c, roots()) */
static const char *service_image(const char *machine, const char *svc)
{
	static struct image *all;
	static int n = -1;
	const char *dir = read_line(xasprintf("%s/volumes/%s_%s_root/image", home(), machine + strlen("compose-"), svc));
	const char *id = dir ? strrchr(dir, '/') : NULL;

	if (n < 0)
		all = images(&n);
	for (int i = 0; id && i < n; i++)
		if (!strcmp(all[i].id, id + 1))
			return all[i].ref;
	return "";
}

/* "web   running (healthy)  123   8080->80/tcp" */
static struct item service(const char *machine, char *l)
{
	struct item c = { .state = "", .status = "", .ports = "", .command = "" };

	c.name = strsep(&l, " ");
	c.image = service_image(machine, c.name);
	if (!l)
		return c;
	l += strspn(l, " ");
	size_t n = strcspn(l, " ");
	c.state = strndup(l, n);
	if (l[n] == ' ' && l[n + 1] == '(')
		n += strcspn(l + n, ")") + 1;
	c.status = strndup(l, n);
	l += n;
	l += strspn(l, " ");
	c.pid = atoi(l);		/* "-": 0 */
	l += strcspn(l, " ");
	c.ports = strdup(l + strspn(l, " "));
	return c;
}

static struct item *services(const char *name, int *n)
{
	char *v[] = { "/usr/local/bin/linoxs-compose", "ps" }, *said = ask(name, 0, 2, v), *l;
	struct item *all = NULL;
	int np;

	*n = 0;
	strsep(&said, "\n");		/* the headings */
	while ((l = strsep(&said, "\n")))
		if (*l)
			all = more(all, n, service(name, l));
	struct proc *p = processes(name, &np);
	/* Each process belongs to the service whose first one is above it. All
	 * of them are below that: it is the first in its PID namespace */
	for (int i = 0; i < np; i++) {
		int pid = p[i].pid, k = *n;

		for (int depth = 0; pid > 1 && depth < 1000; depth++) {
			for (k = 0; k < *n && all[k].pid != pid; k++)
				;
			if (k < *n)
				break;
			int j = 0;
			while (j < np && p[j].pid != pid)
				j++;
			pid = j < np ? p[j].up : 0;
		}
		if (pid > 1 && k < *n) {
			all[k].processes++;
			all[k].memory += p[i].bytes;
		}
	}
	return all;
}

int whats_in(const char *name, int all, int quiet, const char *format)
{
	struct list lines = { 0 };
	struct ses_info inf;
	int n = 0, compose = !strncmp(name, "compose-", 8) && !access(file_of(name, "compose"), R_OK);

	if (is_paused(name))
		fail("%s is paused (linoxs unpause %s)", name, name);
	if (!env_info(name, &inf))
		fail("%s is not running", name);
	struct item *c = compose ? services(name, &n) : programs(name, &n);
	if (format && !strcmp(format, "json")) {
		struct js *o = js_obj(), *a = js_arr();
		struct buf b = { 0 };
		for (int i = 0; i < n; i++) {
			struct js *e = js_obj();
			for (size_t f = 0; fields[f][0]; f++)
				js_set(e, fields[f][0], f == 5 ? c[i].processes ? js_num(c[i].memory) : js_null() :
				       f == 6 ? js_num(c[i].processes) : js_str(field_of(&c[i], f, 1)));
			if (all || !compose || c[i].processes)
				js_add(a, e);
		}
		js_set(o, "Kind", js_str(compose ? "compose" : "programs"));
		js_set(o, "Items", a);
		js_print(&b, o, -1);
		put(&b, "\n", 1);
		fwrite(b.s, 1, b.len, stdout);
		return 0;
	}
	const char *f = quiet ? "{{.Names}}" : format ? format : compose ?
		"table {{.Names}}\t{{.Image}}\t{{.Status}}\t{{.Memory}}\t{{.Ports}}" :
		"table {{.Names}}\t{{.Processes}}\t{{.Memory}}\t{{.Command}}";
	int table = !strncmp(f, "table ", 6);
	if (table) {
		f += 6;
		add(&lines, fill_in(f, fields, field_of, NULL, 0));
	}
	for (int i = 0; i < n; i++)
		if (all || !compose || c[i].processes)
			add(&lines, fill_in(f, fields, field_of, &c[i], 0));
	if (table)
		columns(&lines);
	else
		for (int i = 0; i < lines.n; i++)
			puts(lines.v[i]);
	return 0;
}

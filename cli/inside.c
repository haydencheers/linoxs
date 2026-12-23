// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs ps --in NAME: the containers inside a running environment, which the
 * Mac app shows too. Three kinds:
 *   compose  a project's services, if NAME is its machine (compose-run.c)
 *   docker   those of a dockerd that runs in NAME
 *   podman   root's, if root has used podman there
 * It only looks: it starts neither NAME nor a daemon in it.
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

/* Lines: "R KIND", it is there; "C KIND ID NAME IMAGE STATE STATUS PORTS", a
 * container (tabs between); "S ...", a line of linoxs-compose ps; "E KIND", it
 * did not answer. dockerd is looked for by its process: with systemd, asking
 * its socket would start it. */
static const char script[] =
	"PATH=$PATH:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin\n"
	"t=; command -v timeout >/dev/null && t='timeout 5'\n"
	"list() { echo \"R\t$1\"; $t $1 ps -a --format \"C\t$1\t{{.ID}}\t{{.Names}}\t{{.Image}}\t{{.State}}\t{{.Status}}\t{{.Ports}}\""
	" 2>/dev/null </dev/null || echo \"E\t$1\"; }\n"
	"if [ \"$1\" = compose ]; then echo 'R\tcompose'; linoxs-compose ps 2>/dev/null | sed '1d;s/^/S\t/'; fi\n"
	"p=$(cat /var/run/docker.pid 2>/dev/null)\n"
	"[ -n \"$p\" ] && [ \"$(cat /proc/$p/comm 2>/dev/null)\" = dockerd ] && command -v docker >/dev/null && list docker\n"
	"[ -d /var/lib/containers/storage ] && command -v podman >/dev/null && list podman\n"
	"exit 0\n";

struct inner { const char *kind, *id, *name, *image, *state, *status, *ports; };

static const char *const fields[][2] = {
	{ "ID", "CONTAINER ID" }, { "Names", "NAMES" }, { "Image", "IMAGE" }, { "State", "STATE" },
	{ "Status", "STATUS" }, { "Ports", "PORTS" }, { "Runtime", "RUNTIME" }, { 0 },
};

static const char *field_of(const void *of, size_t f, int full)
{
	const struct inner *c = of;
	const char *v[] = { c->id, c->name, c->image, c->state, c->status, c->ports, c->kind };

	(void)full;
	return v[f];
}

/* What the script says in NAME; it ends after 20 s whatever happens there */
static char *ask(const char *name, int compose)
{
	struct buf out = { 0 };
	int p[2], st;
	char b[4096];
	ssize_t n;

	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	fflush(NULL);
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (!pid) {
		char *v[] = { "/bin/sh", "-c", (char *)script, "sh", compose ? "compose" : "" };
		struct opts as = { .user = "0", .workdir = "/" };
		struct buf req = { 0 };
		int started;

		dup2(p[1], 1);
		close(p[0]);
		close(p[1]);
		alarm(20);
		build_request(name, &as, 0, 5, v, &req);
		int s = reach(name, NULL, &started);
		_exit(s < 0 ? 125 : attend(s, &req, S_OPEN, SES_NO_LOGIN, 0));
	}
	close(p[1]);
	puts_(&out, "");
	while ((n = read(p[0], b, sizeof(b))) > 0 || (n < 0 && errno == EINTR))
		if (n > 0)
			put(&out, b, (size_t)n);
	close(p[0]);
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	if (WIFSIGNALED(st))
		fail("%s did not answer", name);
	/* 126, 127: no shell in it, so nothing that we could ask */
	int code = WEXITSTATUS(st);
	if (code && code != 126 && code != 127 && is_up(name))
		fail("%s could not be asked for its containers (%d)", name, code);
	put(&out, "", 1);
	return code ? strdup("") : out.s;
}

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
static struct inner service(const char *machine, char *l)
{
	struct inner c = { .kind = "compose", .id = "" };
	char *w = strsep(&l, " ");

	c.name = w;
	c.image = service_image(machine, w);
	l += l ? strspn(l, " ") : 0;
	c.state = c.status = c.ports = "";
	if (!l)
		return c;
	size_t n = strcspn(l, " ");
	c.state = strndup(l, n);
	if (l[n] == ' ' && l[n + 1] == '(')
		n += strcspn(l + n, ")") + 1;
	c.status = strndup(l, n);
	l += n;
	l += strspn(l, " ");
	l += strcspn(l, " ");		/* its process */
	c.ports = strdup(l + strspn(l, " "));
	return c;
}

int containers_in(const char *name, int all, int quiet, const char *format)
{
	struct list lines = { 0 }, kinds = { 0 };
	struct inner *c = NULL;
	struct ses_info inf;
	int n = 0, json = format && !strcmp(format, "json");
	int compose = !strncmp(name, "compose-", 8) && !access(file_of(name, "compose"), R_OK);
	const char *silent = NULL;

	if (is_paused(name))
		fail("%s is paused (linoxs unpause %s)", name, name);
	if (!env_info(name, &inf))
		fail("%s is not running", name);
	char *said = ask(name, compose), *l;
	while ((l = strsep(&said, "\n"))) {
		char *kind = l + 2;
		if (!*l || l[1] != '\t')
			continue;
		if (*l == 'R')
			add(&kinds, kind);
		if (*l == 'E')
			silent = kind;
		if (*l != 'C' && *l != 'S')
			continue;
		struct inner x;
		if (*l == 'S') {
			x = service(name, kind);
		} else {
			const char *f[7];
			for (int i = 0; i < 7; i++) {
				f[i] = strsep(&kind, "\t");
				if (!f[i])
					f[i] = "";
			}
			x = (struct inner){ f[0], strndup(f[1], 12), f[2], f[3], f[4], f[5], f[6] };
		}
		if (!all && strcmp(x.state, "running") && strcmp(x.state, "paused"))
			continue;
		c = realloc(c, (size_t)(n + 1) * sizeof(*c));
		if (!c)
			fail("out of memory");
		c[n++] = x;
	}
	if (silent)
		fail("%s in %s did not answer", silent, name);
	if (json) {
		struct js *o = js_obj(), *k = js_arr(), *a = js_arr();
		struct buf b = { 0 };
		for (int i = 0; i < kinds.n; i++)
			js_add(k, js_str(kinds.v[i]));
		for (int i = 0; i < n; i++) {
			struct js *e = js_obj();
			for (size_t f = 0; fields[f][0]; f++)
				js_set(e, fields[f][0], js_str(field_of(&c[i], f, 0)));
			js_add(a, e);
		}
		js_set(o, "Runtimes", k);
		js_set(o, "Containers", a);
		js_print(&b, o, -1);
		put(&b, "\n", 1);
		fwrite(b.s, 1, b.len, stdout);
		return 0;
	}
	const char *f = quiet ? "{{.Names}}" : format ? format :
		"table {{.Names}}\t{{.Image}}\t{{.Status}}\t{{.Ports}}\t{{.Runtime}}";
	int table = !strncmp(f, "table ", 6);
	if (table) {
		f += 6;
		add(&lines, fill_in(f, fields, field_of, NULL, 0));
	}
	for (int i = 0; i < n; i++)
		add(&lines, fill_in(f, fields, field_of, &c[i], 0));
	if (table)
		columns(&lines);
	else
		for (int i = 0; i < lines.n; i++)
			puts(lines.v[i]);
	if (!kinds.n)
		fprintf(stderr, "linoxs: neither Docker nor Podman runs in %s, and it is not a Compose project's machine\n", name);
	return 0;
}

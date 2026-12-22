// SPDX-License-Identifier: GPL-2.0
/*
 * Reading compose.yaml (plan R.8, decision 0021) with libyaml: the parts of
 * the Compose specification that one machine for a project needs. What is
 * not read is said, not ignored silently, unless it changes nothing here
 * (networks: all services are on one).
 *
 * Variables as docker compose: ${NAME}, ${NAME:-default}, ${NAME-default},
 * ${NAME:?message}, $NAME and $$, from the environment and then from the
 * project's .env.
 */
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yaml.h>

#include "cli.h"
#include "compose.h"
#include "env.h"

static const char *file_name;
static struct list dotenv;	/* NAME=VALUE from .env */

static void bad(const yaml_node_t *n, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void bad(const yaml_node_t *n, const char *fmt, ...)
{
	char msg[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	fail("%s:%lu: %s", file_name, n ? (unsigned long)n->start_mark.line + 1 : 0UL, msg);
}

static const char *var(const char *name)
{
	const char *v = getenv(name);
	size_t n = strlen(name);

	if (v)
		return v;
	for (int i = dotenv.n - 1; i >= 0; i--)
		if (!strncmp(dotenv.v[i], name, n) && dotenv.v[i][n] == '=')
			return dotenv.v[i] + n + 1;
	return NULL;
}

/* S with its variables filled in */
static char *subst(const yaml_node_t *at, const char *s)
{
	struct buf b = { 0 };

	puts_(&b, "");
	for (const char *p = s; *p; p++) {
		if (*p != '$') {
			put(&b, p, 1);
			continue;
		}
		if (p[1] == '$') {
			put(&b, "$", 1);
			p++;
			continue;
		}
		char name[256];
		size_t n = 0;
		const char *how = "", *word = "";
		char wbuf[1024];
		if (p[1] == '{') {
			const char *q = p + 2;
			while ((isalnum((unsigned char)*q) || *q == '_') && n < sizeof(name) - 1)
				name[n++] = *q++;
			name[n] = 0;
			if (*q == ':' && strchr("-?+", q[1]))
				how = q[1] == '-' ? ":-" : q[1] == '?' ? ":?" : ":+", q += 2;
			else if (*q && strchr("-?+", *q))
				how = *q == '-' ? "-" : *q == '?' ? "?" : "+", q++;
			size_t w = 0;
			int depth = 0;
			while (*q && (*q != '}' || depth) && w < sizeof(wbuf) - 1) {
				depth += *q == '{';
				depth -= *q == '}';
				wbuf[w++] = *q++;
			}
			wbuf[w] = 0;
			if (*q != '}')
				bad(at, "%s: a ${ without its }", s);
			word = *how ? subst(at, wbuf) : "";
			p = q;
		} else if (isalpha((unsigned char)p[1]) || p[1] == '_') {
			const char *q = p + 1;
			while ((isalnum((unsigned char)*q) || *q == '_') && n < sizeof(name) - 1)
				name[n++] = *q++;
			name[n] = 0;
			p = q - 1;
		} else {
			put(&b, p, 1);
			continue;
		}
		const char *v = var(name);
		int set = v != NULL, full = v && *v;
		if (!strcmp(how, ":-"))
			v = full ? v : word;
		else if (!strcmp(how, "-"))
			v = set ? v : word;
		else if (!strcmp(how, ":+"))
			v = full ? word : "";
		else if (!strcmp(how, "+"))
			v = set ? word : "";
		else if (!strcmp(how, ":?") && !full)
			bad(at, "%s: %s", name, *word ? word : "needs a value");
		else if (!strcmp(how, "?") && !set)
			bad(at, "%s: %s", name, *word ? word : "needs a value");
		if (!v) {
			fprintf(stderr, "linoxs: compose: %s is not set; it is empty here\n", name);
			v = "";
		}
		puts_(&b, v);
	}
	return b.s;
}

static void read_dotenv(const char *dir)
{
	FILE *f = fopen(xasprintf("%s/.env", dir), "r");
	char line[4096];

	while (f && fgets(line, sizeof(line), f)) {
		char *s = line;
		s[strcspn(s, "\r\n")] = 0;
		while (isspace((unsigned char)*s))
			s++;
		if (!*s || *s == '#')
			continue;
		if (!strncmp(s, "export ", 7))
			s += 7;
		char *eq = strchr(s, '=');
		if (!eq)
			continue;
		char *v = eq + 1;
		size_t vl = strlen(v);
		if (vl >= 2 && (*v == '"' || *v == '\'') && v[vl - 1] == *v) {
			v[vl - 1] = 0;
			v++;
		}
		*eq = 0;
		add(&dotenv, xasprintf("%s=%s", s, v));
	}
	if (f)
		fclose(f);
}

/* ---- the YAML tree ---- */

static yaml_document_t doc;

static yaml_node_t *node(int i)
{
	return yaml_document_get_node(&doc, i);
}

static int is_map(const yaml_node_t *n) { return n && n->type == YAML_MAPPING_NODE; }
static int is_seq(const yaml_node_t *n) { return n && n->type == YAML_SEQUENCE_NODE; }
static int is_scalar(const yaml_node_t *n) { return n && n->type == YAML_SCALAR_NODE; }

static const char *raw(const yaml_node_t *n)
{
	return is_scalar(n) ? (const char *)n->data.scalar.value : NULL;
}

/* A scalar, with variables filled in */
static char *text(const yaml_node_t *n, const char *what)
{
	if (!is_scalar(n))
		bad(n, "%s: a single value is wanted here", what);
	return subst(n, raw(n));
}

static int truth(const yaml_node_t *n, const char *what)
{
	const char *v = text(n, what);
	if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcmp(v, "1"))
		return 1;
	if (!strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcmp(v, "0"))
		return 0;
	bad(n, "%s: true or false", what);
}

#define EACH_PAIR(m, k, v) \
	for (yaml_node_pair_t *_p = (m)->data.mapping.pairs.start; _p < (m)->data.mapping.pairs.top; _p++) \
		for (yaml_node_t *k = node(_p->key), *v = node(_p->value), *_once = k; _once; _once = NULL)
#define EACH_ITEM(s, v) \
	for (yaml_node_item_t *_i = (s)->data.sequence.items.start; _i < (s)->data.sequence.items.top; _i++) \
		for (yaml_node_t *v = node(*_i), *_once = v; _once; _once = NULL)

static yaml_node_t *get(const yaml_node_t *m, const char *key)
{
	if (!is_map(m))
		return NULL;
	EACH_PAIR(m, k, v)
		if (raw(k) && !strcmp(raw(k), key))
			return v;
	return NULL;
}

/* A command: a list of words, or one string split as a shell would on spaces
 * and quotes (compose's way) */
static void words(const yaml_node_t *n, struct list *out, const char *what)
{
	if (is_seq(n)) {
		EACH_ITEM(n, v)
			add(out, text(v, what));
		return;
	}
	const char *s = text(n, what);
	struct buf w = { 0 };
	int in = 0, q = 0;
	for (const char *p = s;; p++) {
		if (!*p || (!q && isspace((unsigned char)*p))) {
			if (in) {
				add(out, w.s ? w.s : strdup(""));
				w = (struct buf){ 0 };
			}
			in = 0;
			if (!*p)
				break;
			continue;
		}
		in = 1;
		if (!q && (*p == '"' || *p == '\'')) {
			q = *p;
			puts_(&w, "");
		} else if (q && *p == q) {
			q = 0;
		} else if (*p == '\\' && q != '\'' && p[1]) {
			put(&w, ++p, 1);
			puts_(&w, "");
		} else {
			put(&w, p, 1);
			puts_(&w, "");
		}
	}
	if (q)
		bad(n, "%s: a quote without its end", what);
}

/* NAME=VALUE pairs: a map, or a list of NAME=VALUE (NAME alone: from ours) */
static void pairs(const yaml_node_t *n, struct list *out, const char *what, int from_env)
{
	if (is_map(n)) {
		EACH_PAIR(n, k, v) {
			const char *key = text(k, what);
			if (v->type == YAML_SCALAR_NODE && (!*raw(v) || !strcmp(raw(v), "~") || !strcmp(raw(v), "null")) &&
			    v->data.scalar.style == YAML_PLAIN_SCALAR_STYLE) {
				const char *e = from_env ? var(key) : "";
				if (e)
					add(out, xasprintf("%s=%s", key, e));
			} else {
				add(out, xasprintf("%s=%s", key, text(v, what)));
			}
		}
	} else if (is_seq(n)) {
		EACH_ITEM(n, v) {
			const char *s = text(v, what);
			if (strchr(s, '='))
				add(out, s);
			else if (from_env && var(s))
				add(out, xasprintf("%s=%s", s, var(s)));
		}
	} else {
		bad(n, "%s: a map or a list", what);
	}
}

/* build: a folder, or context, dockerfile, args and target */
static void read_build(struct service *s, const yaml_node_t *v, const char *what)
{
	s->has_build = 1;
	s->build_ctx = ".";
	if (v->type == YAML_SCALAR_NODE) {
		s->build_ctx = text(v, what);
		return;
	}
	if (!is_map(v))
		bad(v, "%s: a folder, or a map with context", what);
	EACH_PAIR(v, kn, x) {
		const char *k = text(kn, what);
		if (!strcmp(k, "context"))
			s->build_ctx = text(x, what);
		else if (!strcmp(k, "dockerfile"))
			s->build_file = text(x, what);
		else if (!strcmp(k, "target"))
			s->build_target = text(x, what);
		else if (!strcmp(k, "args"))
			pairs(x, &s->build_args, what, 1);
		else
			fprintf(stderr, "linoxs: compose: %s:%lu: %s.%s is not read here\n", file_name,
				(unsigned long)kn->start_mark.line + 1, what, k);
	}
}

static const char *const known_service[] = {
	"image", "command", "entrypoint", "environment", "env_file", "ports", "volumes", "depends_on",
	"working_dir", "user", "restart", "hostname", "networks", "tty", "stdin_open", "expose",
	"extra_hosts", "container_name", "healthcheck", "labels", "stop_signal", "stop_grace_period",
	"init", "deploy", "logging", "platform", "pull_policy", "cap_add", "cap_drop", "privileged",
	"read_only", "shm_size", "ulimits", "sysctls", "tmpfs", "dns", "dns_search", "domainname",
	"security_opt", "group_add", "profiles", "mem_limit", "cpus", "network_mode", "build", NULL };

static int known(const char *k, const char *const *list)
{
	for (int i = 0; list[i]; i++)
		if (!strcmp(k, list[i]))
			return 1;
	return 0;
}

/* healthcheck: test (a string is CMD-SHELL), interval, timeout,
 * start_period, start_interval, retries, disable */
static void read_health(struct service *s, const yaml_node_t *m, const char *what)
{
	static const char *const keys[] = { "interval", "timeout", "start_period", "start_interval" };
	long long *at[] = { &s->h_interval, &s->h_timeout, &s->h_start, &s->h_start_interval };

	if (!is_map(m))
		bad(m, "%s: a map is wanted", what);
	s->has_health = 1;
	for (int i = 0; i < 4; i++) {
		yaml_node_t *t = get(m, keys[i]);
		*at[i] = t ? health_duration(text(t, what)) : -1;
		if (t && *at[i] < 0)
			bad(t, "%s.%s: a time, as 1m30s", what, keys[i]);
	}
	yaml_node_t *t = get(m, "retries");
	if (t) {
		s->h_retries = atoi(text(t, what));
		if (s->h_retries <= 0)
			bad(t, "%s.retries: a number above 0", what);
	}
	t = get(m, "disable");
	if (t && truth(t, what)) {
		add(&s->health_test, "NONE");
		return;
	}
	t = get(m, "test");
	if (!t)
		return;
	if (is_seq(t)) {
		words(t, &s->health_test, what);
		if (!s->health_test.n || (strcmp(s->health_test.v[0], "CMD") && strcmp(s->health_test.v[0], "CMD-SHELL") &&
					  strcmp(s->health_test.v[0], "NONE")))
			bad(t, "%s.test: a list starts with CMD, CMD-SHELL or NONE", what);
	} else {
		add(&s->health_test, "CMD-SHELL");
		add(&s->health_test, text(t, what));
	}
}

static void read_service(struct service *s, const yaml_node_t *m)
{
	if (!is_map(m))
		bad(m, "service %s: a map is wanted", s->name);
	EACH_PAIR(m, kn, v) {
		const char *k = raw(kn);
		char *what = xasprintf("%s.%s", s->name, k ? k : "?");
		if (!k || !known(k, known_service)) {
			fprintf(stderr, "linoxs: compose: %s:%lu: %s is not read here\n", file_name,
				(unsigned long)kn->start_mark.line + 1, what);
			continue;
		}
		if (!strcmp(k, "image"))
			s->image = text(v, what);
		else if (!strcmp(k, "build"))
			read_build(s, v, what);
		else if (!strcmp(k, "command"))
			words(v, &s->command, what), s->has_command = 1;
		else if (!strcmp(k, "healthcheck"))
			read_health(s, v, what);
		else if (!strcmp(k, "entrypoint"))
			words(v, &s->entrypoint, what), s->has_entrypoint = 1;
		else if (!strcmp(k, "environment"))
			pairs(v, &s->env, what, 1);
		else if (!strcmp(k, "env_file")) {
			if (is_seq(v)) {
				EACH_ITEM(v, f)
					add(&s->env_files, is_map(f) ? text(get(f, "path"), what) : text(f, what));
			} else {
				add(&s->env_files, text(v, what));
			}
		} else if (!strcmp(k, "ports")) {
			if (!is_seq(v))
				bad(v, "%s: a list", what);
			EACH_ITEM(v, p) {
				if (is_map(p)) {
					const char *t = get(p, "target") ? text(get(p, "target"), what) : NULL;
					const char *pub = get(p, "published") ? text(get(p, "published"), what) : t;
					const char *ip = get(p, "host_ip") ? text(get(p, "host_ip"), what) : NULL;
					const char *proto = get(p, "protocol") ? text(get(p, "protocol"), what) : "tcp";
					if (!t)
						bad(p, "%s: target is wanted", what);
					add(&s->ports, xasprintf("%s%s%s:%s/%s", ip ? ip : "", ip ? ":" : "", pub, t, proto));
				} else {
					add(&s->ports, text(p, what));
				}
			}
		} else if (!strcmp(k, "volumes")) {
			if (!is_seq(v))
				bad(v, "%s: a list", what);
			EACH_ITEM(v, p) {
				if (is_map(p)) {
					const char *type = get(p, "type") ? text(get(p, "type"), what) : "volume";
					const char *src = get(p, "source") ? text(get(p, "source"), what) : "";
					const char *dst = get(p, "target") ? text(get(p, "target"), what) : NULL;
					int ro = get(p, "read_only") && truth(get(p, "read_only"), what);
					if (!dst)
						bad(p, "%s: target is wanted", what);
					if (strcmp(type, "volume") && strcmp(type, "bind") && strcmp(type, "tmpfs"))
						bad(p, "%s: type %s is not read here", what, type);
					if (!strcmp(type, "tmpfs"))
						add(&s->tmpfs, dst);
					else
						add(&s->volumes, xasprintf("%s:%s%s", src, dst, ro ? ":ro" : ""));
				} else {
					add(&s->volumes, text(p, what));
				}
			}
		} else if (!strcmp(k, "depends_on")) {
			if (is_seq(v)) {
				EACH_ITEM(v, d)
					add(&s->depends, text(d, what));
			} else if (is_map(v)) {
				EACH_PAIR(v, d, how) {
					yaml_node_t *c = is_map(how) ? get(how, "condition") : NULL;
					const char *cond = c ? text(c, what) : "service_started";
					if (strcmp(cond, "service_started") && strcmp(cond, "service_healthy") &&
					    strcmp(cond, "service_completed_successfully"))
						bad(c, "%s: condition %s: service_started, service_healthy or "
						       "service_completed_successfully", what, cond);
					add(&s->depends, text(d, what));
					add(&s->conditions, cond);
				}
			} else {
				bad(v, "%s: a list or a map", what);
			}
		} else if (!strcmp(k, "working_dir"))
			s->workdir = text(v, what);
		else if (!strcmp(k, "user"))
			s->user = text(v, what);
		else if (!strcmp(k, "restart"))
			s->restart = text(v, what);
		else if (!strcmp(k, "hostname"))
			s->hostname = text(v, what);
		else if (!strcmp(k, "tty"))
			s->tty = truth(v, what);
		else if (!strcmp(k, "extra_hosts"))
			pairs(v, &s->hosts, what, 0);
		else if (!strcmp(k, "tmpfs")) {
			if (is_seq(v)) {
				EACH_ITEM(v, t)
					add(&s->tmpfs, text(t, what));
			} else {
				add(&s->tmpfs, text(v, what));
			}
		} else if (!strcmp(k, "stop_signal"))
			s->stop_signal = text(v, what);
		else if (!strcmp(k, "stop_grace_period")) {
			s->stop_grace = health_duration(text(v, what));
			if (s->stop_grace < 0)
				fail("compose: %s:%lu: %s: want a duration, such as 30s or 1m30s", file_name,
				     (unsigned long)kn->start_mark.line + 1, what);
		} else if (!strcmp(k, "init"))
			s->init = truth(v, what);
		else if (!strcmp(k, "platform")) {
			const char *pf = text(v, what);
			if (!strcmp(pf, "linux/amd64") || !strcmp(pf, "linux/x86_64"))
				s->platform = "linux/amd64";
			else if (strcmp(pf, "linux/arm64") && strcmp(pf, "linux/arm64/v8") && strcmp(pf, "linux"))
				fail("compose: %s:%lu: platform %s: linux/arm64, or linux/amd64 under emulation", file_name,
				     (unsigned long)kn->start_mark.line + 1, pf);
		}
		else if (!strcmp(k, "networks")) {
			if (is_map(v)) {
				EACH_PAIR(v, nk, nv) {
					(void)nk;
					yaml_node_t *al = get(nv, "aliases");
					if (is_seq(al)) {
						EACH_ITEM(al, a)
							add(&s->aliases, text(a, what));
					}
				}
			}
		} else if (!strcmp(k, "network_mode")) {
			bad(v, "%s: all services of a project share one network here", what);
		} else if (!strcmp(k, "profiles")) {
			EACH_ITEM(v, p)
				add(&s->profiles, text(p, what));
		} else if (!strcmp(k, "stdin_open") || !strcmp(k, "expose") || !strcmp(k, "container_name") ||
			   !strcmp(k, "labels") || !strcmp(k, "logging") ||
			   !strcmp(k, "pull_policy") || !strcmp(k, "privileged") || !strcmp(k, "deploy")) {
			/* nothing to do here: a machine's processes have all rights,
			 * output is kept in a file, and there is no swarm */
		} else {
			fprintf(stderr, "linoxs: compose: %s:%lu: %s is not carried out yet\n", file_name,
				(unsigned long)kn->start_mark.line + 1, what);
		}
	}
	if (!s->image && !s->has_build)
		bad(m, "service %s: image or build is wanted", s->name);
}

/* DIR/FILE (compose.yaml, compose.yml, docker-compose.yaml or .yml) */
void compose_read(struct project *p, const char *dir, const char *file)
{
	static const char *const names[] = { "compose.yaml", "compose.yml", "docker-compose.yaml",
		"docker-compose.yml", NULL };
	FILE *f = NULL;

	if (file) {
		f = fopen(file, "rb");
		file_name = file;
	}
	for (int i = 0; !file && names[i] && !f; i++) {
		file_name = xasprintf("%s/%s", dir, names[i]);
		f = fopen(file_name, "rb");
	}
	if (!f)
		fail("%s: %s", file ? file : xasprintf("%s/compose.yaml", dir), file ? strerror(errno) :
		     "no compose.yaml here (nor compose.yml, docker-compose.yaml or .yml)");
	read_dotenv(dir);

	yaml_parser_t parser;
	yaml_parser_initialize(&parser);
	yaml_parser_set_input_file(&parser, f);
	if (!yaml_parser_load(&parser, &doc))
		fail("%s:%lu: %s", file_name, (unsigned long)parser.problem_mark.line + 1,
		     parser.problem ? parser.problem : "not YAML");
	fclose(f);
	yaml_node_t *root = yaml_document_get_root_node(&doc);
	if (!is_map(root))
		bad(root, "a map with services: is wanted");

	p->dir = dir;
	if (get(root, "name"))
		p->name = text(get(root, "name"), "name");
	yaml_node_t *svcs = get(root, "services");
	if (!is_map(svcs))
		bad(root, "services: is wanted");
	EACH_PAIR(svcs, k, v) {
		if (p->n == MAX_SERVICES)
			bad(k, "more than %d services", MAX_SERVICES);
		struct service *s = &p->s[p->n++];
		memset(s, 0, sizeof(*s));
		s->stop_grace = -1;
		s->name = text(k, "a service's name");
		read_service(s, v);
	}
	yaml_node_t *vols = get(root, "volumes");
	if (is_map(vols)) {
		EACH_PAIR(vols, k, v) {
			add(&p->volumes, text(k, "volumes"));
			if (is_map(v) && get(v, "external") && truth(get(v, "external"), "external"))
				add(&p->external, text(k, "volumes"));
		}
	}
	for (const char *const *k = (const char *const[]){ "configs", "secrets", NULL }; *k; k++)
		if (get(root, *k))
			fprintf(stderr, "linoxs: compose: %s: %s is not carried out yet\n", file_name, *k);
	yaml_parser_delete(&parser);
}

// SPDX-License-Identifier: GPL-2.0
/*
 * Health checks of containers, as docker's. The image's HEALTHCHECK and the
 * options --health-* become the file `healthcheck` when the container is
 * made. Its keeper (env.c) runs the check beside the main program and writes
 * the file `health`, which ps and inspect read. Both files are what docker's
 * inspect shows (Config.Healthcheck and State.Health).
 */
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "env.h"
#include "json.h"

/* Go's durations, "1m30s", in ns; -1: not one */
long long health_duration(const char *s)
{
	static const struct { const char *unit; double ns; } u[] = {
		{ "ns", 1 }, { "us", 1e3 }, { "ms", 1e6 }, { "s", 1e9 }, { "m", 60e9 }, { "h", 3600e9 } };
	double all = 0;

	if (!strcmp(s, "0"))
		return 0;
	if (!*s)
		return -1;
	while (*s) {
		char *end;
		size_t i, n;

		if (!isdigit((unsigned char)*s) && *s != '.')
			return -1;
		double d = strtod(s, &end);
		for (n = 0; isalpha((unsigned char)end[n]); n++)
			;
		for (i = 0; i < 6; i++)
			if (strlen(u[i].unit) == n && !strncmp(u[i].unit, end, n))
				break;
		if (i == 6 || end == s)
			return -1;
		all += d * u[i].ns;
		s = end + n;
	}
	return all < 9e18 ? (long long)all : -1;
}

#define duration health_duration

static const struct { const char *option, *key; } times[] = {
	{ "interval", "Interval" }, { "timeout", "Timeout" }, { "start-period", "StartPeriod" },
	{ "start-interval", "StartInterval" },
};

/* --health-NAME VALUE, or no-healthcheck */
void health_option(struct opts *o, const char *name, const char *v)
{
	if (!strncmp(name, "health-", 7))
		name += 7;
	if (!strcmp(name, "retries")) {
		if (!*v || strspn(v, "0123456789") != strlen(v) || strlen(v) > 9)
			fail("--health-retries %s: want a number", v);
	} else if (strcmp(name, "cmd") && strcmp(name, "no-healthcheck")) {
		long long n = duration(v);
		if (n < 0 || (n && n < 1000000))
			fail("--health-%s %s: want a time of 1ms or more, e.g. 1m30s", name, v);
	}
	add(&o->health, xasprintf("%s=%s", name, v));
}

void health_options_ok(const struct opts *o)
{
	int none = 0;

	for (int i = 0; i < o->health.n; i++)
		none += !strncmp(o->health.v[i], "no-healthcheck=", 15);
	if (none && none < o->health.n)
		fail("--no-healthcheck conflicts with --health-* options");
}

/* The file `healthcheck` in DIR, from the image and the options */
void health_make(const char *dir, const char *image_id, const struct opts *o)
{
	struct js *img = js_get(js_get(image_config(image_id), "config"), "Healthcheck"), *h = js_obj(), *x;
	int none = 0;
	struct buf b = { 0 };

	health_options_ok(o);

	for (int i = 0; i < o->health.n; i++) {
		const char *s = o->health.v[i], *v = strchr(s, '=') + 1;

		if (!strncmp(s, "no-healthcheck=", 15)) {
			none = 1;
			continue;
		}
		if (!strncmp(s, "cmd=", 4) && *v)
			js_set(h, "Test", js_add(js_add(js_arr(), js_str("CMD-SHELL")), js_str(v)));
		if (!strncmp(s, "retries=", 8) && atoi(v))
			js_set(h, "Retries", js_num(atoi(v)));
		for (int k = 0; k < 4; k++)
			if (strlen(times[k].option) == (size_t)(v - s - 1) && !strncmp(times[k].option, s, (size_t)(v - s - 1)) &&
			    duration(v))
				js_set(h, times[k].key, js_num(duration(v)));
	}
	if (none)
		js_set(h, "Test", js_add(js_arr(), js_str("NONE")));
	if (!h->n && !img)
		return;
	/* what the options do not say, the image does; in docker's order */
	static const char *const keys[] = { "Test", "Interval", "Timeout", "StartPeriod", "StartInterval", "Retries" };
	struct js *all = js_obj();
	for (int i = 0; i < 6; i++)
		if ((x = js_get(h, keys[i])) || (x = js_get(img, keys[i])))
			js_set(all, keys[i], x);
	js_print(&b, all, -1);
	FILE *f = fopen(xasprintf("%s/healthcheck", dir), "w");
	if (!f || fputs(b.s, f) < 0 || fclose(f))
		fail("%s: %s", dir, strerror(errno));
}

static struct js *from(const char *name, const char *file)
{
	char *s = read_file(file_of(name, file));

	return s ? js_parse(s) : NULL;
}

struct js *health_config(const char *name)
{
	return from(name, "healthcheck");
}

struct js *health_state(const char *name)
{
	return from(name, "health");
}

/* For ps: NULL if it has no check */
const char *health_word(const char *name)
{
	struct js *x = js_get(health_state(name), "Status");

	return x && x->t == JS_STR ? x->s : NULL;
}

/* ---- in the keeper ---- */

#define LOGGED 5		/* how many results are kept */
#define OUTPUT 4096		/* and how much of what it wrote */

static struct {
	int on, runs, streak, retries;
	const char *status, *file, *new_file;
	long long interval, timeout, start_period, start_interval;	/* ms */
	long long began, next;		/* now_ms() */
	uint32_t id;			/* the check that is running, or 0 */
	long long since, deadline;	/* when that began (wall_ms()), and must end */
	struct buf req, out, text;
	char *log[LOGGED];		/* JSON, the oldest first */
	int nlog;
} h;

static long long ms_of(const struct js *c, const char *key, long long or_else)
{
	struct js *x = js_get(c, key);
	long long n = x && x->t == JS_NUM ? atoll(x->s) / 1000000 : 0;

	return n > 0 ? n : or_else;
}

static void save(void)
{
	FILE *f = fopen(h.new_file, "w");

	if (!f)
		return;
	fprintf(f, "{\"Status\":\"%s\",\"FailingStreak\":%d,\"Log\":[", h.status, h.streak);
	for (int i = 0; i < h.nlog; i++)
		fprintf(f, "%s%s", i ? "," : "", h.log[i]);
	fputs("]}", f);
	if (!fclose(f))
		rename(h.new_file, h.file);
}

/* Before the VM starts */
void health_load(const char *name, const struct opts *o)
{
	struct js *c = health_config(name), *t = js_get(c, "Test"), *x, *old;
	struct opts as = *o;
	char **argv;
	int n = 0;

	if (!t || t->t != JS_ARR || t->n < 2 || (strcmp(t->v[0]->s, "CMD") && strcmp(t->v[0]->s, "CMD-SHELL")))
		return;
	argv = calloc((size_t)t->n + 3, sizeof(*argv));
	if (!strcmp(t->v[0]->s, "CMD-SHELL")) {
		argv[n++] = "/bin/sh";
		argv[n++] = "-c";
	}
	for (int i = 1; i < t->n; i++)
		argv[n++] = (char *)t->v[i]->s;
	as.entrypoint = NULL;
	build_request(name, &as, 0, n, argv, &h.req);
	h.interval = ms_of(c, "Interval", 30000);
	h.timeout = ms_of(c, "Timeout", 30000);
	h.start_period = ms_of(c, "StartPeriod", 0);
	h.start_interval = ms_of(c, "StartInterval", 5000);
	x = js_get(c, "Retries");
	h.retries = x && x->t == JS_NUM && atoi(x->s) > 0 ? atoi(x->s) : 3;
	h.file = file_of(name, "health");
	h.new_file = file_of(name, "health.new");
	/* its last results stay, as docker's */
	old = js_get(health_state(name), "Log");
	for (int i = 0; old && old->t == JS_ARR && i < old->n && h.nlog < LOGGED; i++) {
		struct buf b = { 0 };
		js_print(&b, old->v[i], -1);
		h.log[h.nlog++] = b.s;
	}
	h.on = 1;
}

static void plan(void)
{
	int early = h.start_period && !strcmp(h.status, "starting") && now_ms() - h.began < h.start_period;

	h.next = now_ms() + (early ? h.start_interval : h.interval);
}

void health_started(void)
{
	if (!h.on)
		return;
	h.runs = 1;
	h.status = "starting";
	h.streak = 0;
	h.began = now_ms();
	plan();
	save();
}

void health_ended(void)
{
	if (!h.runs)
		return;
	h.runs = 0;
	h.status = "unhealthy";		/* docker's word for it too */
	save();
}

static void result(int status)
{
	const struct js out = { .t = JS_STR, .s = h.out.s };
	char from_[64], to[64], *line;

	time_text(h.since, from_);
	time_text(wall_ms(), to);
	h.text.len = 0;
	js_print(&h.text, &out, -1);
	line = xasprintf("{\"Start\":\"%s\",\"End\":\"%s\",\"ExitCode\":%d,\"Output\":%s}", from_, to, status, h.text.s);
	if (h.nlog == LOGGED) {
		free(h.log[0]);
		memmove(h.log, h.log + 1, sizeof(h.log) - sizeof(*h.log));
		h.nlog--;
	}
	h.log[h.nlog++] = line;
	if (!status) {
		h.streak = 0;
		h.status = "healthy";
	} else if (strcmp(h.status, "starting") || now_ms() - h.began >= h.start_period) {
		if (++h.streak >= h.retries)
			h.status = "unhealthy";
	}
	h.id = 0;
	plan();
	save();
}

/* How long poll may wait, if it would MS (-1: for ever) */
int health_wait(int ms)
{
	long long left;

	if (!h.runs)
		return ms;
	left = (h.id ? h.deadline : h.next) - now_ms();
	left = left < 0 ? 0 : left > 60000 ? 60000 : left;
	return ms < 0 || left < ms ? (int)left : ms;
}

int health_running(void)
{
	return h.id != 0;
}

/* Start or end a check if it is time; 1: one was started, as program *NEXT_ID */
int health_turn(struct buf *out, uint32_t *next_id)
{
	long long now = now_ms();

	if (!h.runs)
		return 0;
	if (h.id && now >= h.deadline) {
		put_frame(out, h.id, S_SIGNAL, SIGKILL, NULL, 0);
		put_frame(out, h.id, S_CLOSE, 0, NULL, 0);
		char *had = strdup(h.out.s);
		h.out.len = 0;
		puts_(&h.out, h.timeout % 1000 ? xasprintf("Health check exceeded timeout (%gs)", (double)h.timeout / 1000) :
		      h.timeout < 60000 ? xasprintf("Health check exceeded timeout (%llds)", h.timeout / 1000) :
		      xasprintf("Health check exceeded timeout (%lldm%llds)", h.timeout / 60000, h.timeout / 1000 % 60));
		if (*had) {
			puts_(&h.out, ": ");
			puts_(&h.out, had);
		}
		free(had);
		result(-1);
	}
	if (h.id || now < h.next)
		return 0;
	h.id = (*next_id)++;
	h.since = wall_ms();
	h.deadline = now + h.timeout;
	h.out.len = 0;
	puts_(&h.out, "");
	put_frame(out, h.id, S_OPEN, 0, h.req.s, h.req.len);
	put_frame(out, h.id, S_EOF, 0, NULL, 0);
	return 1;
}

/* After a pause: as if that time had not passed. */
void health_resumed(void)
{
	if (!h.runs)
		return;
	if (h.id)
		h.deadline = now_ms() + h.timeout;
	else
		plan();
}

/* A frame from the guest: is it the check's? The keeper has acknowledged its
 * output, and counts programs. */
void health_frame(const struct ses_frame *f, const char *p)
{
	if (!h.id || f->id != h.id)
		return;
	if (f->type == S_DATA && h.out.len < OUTPUT) {
		char *nul = memchr(p, 0, f->len);
		size_t n = nul ? (size_t)(nul - p) : f->len;

		put(&h.out, p, n < OUTPUT - h.out.len ? n : OUTPUT - h.out.len);
	}
	if (f->type == S_EXIT)
		result((int)f->arg);
}

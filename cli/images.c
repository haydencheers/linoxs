// SPDX-License-Identifier: GPL-2.0
/*
 * docker's words for images that only read the store, and rmi. What fetches,
 * unpacks or deletes is linoxs-image's (decision 0007).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "json.h"

/* linoxs-image WORD NAMES...; QUIET: what it says only if it fails */
int image_helper(const char *word, const struct list *names, int quiet)
{
	char **v = calloc((size_t)names->n + 3, sizeof(*v));
	FILE *said = quiet ? tmpfile() : NULL;
	int st, c;

	if (!v || (quiet && !said))
		fail("%s", strerror(errno));
	v[0] = xasprintf("%s/linoxs-image", exe_dir());
	v[1] = (char *)word;
	for (int i = 0; i < names->n; i++)
		v[i + 2] = (char *)names->v[i];
	fflush(stdout);
	pid_t pid = fork();
	if (!pid) {
		if (said)
			dup2(fileno(said), 2);
		execv(v[0], v);
		_exit(125);
	}
	if (pid < 0)
		fail("%s: %s", v[0], strerror(errno));
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			fail("%s: %s", v[0], strerror(errno));
	st = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
	if (said && st) {
		rewind(said);
		while ((c = getc(said)) != EOF)
			putc(c, stderr);
	}
	if (said)
		fclose(said);
	free(v);
	return st;
}

static int by_ref(const void *a, const void *b)
{
	return strcmp(((const struct image *)a)->ref, ((const struct image *)b)->ref);
}

/* One name may have an arm64 image (refs/) and an amd64 one (refs-amd64/,
 * decision 0022); each is a row of its own. */
static void images_in(const char *dir, int amd64, struct image **all, int *n, const struct list *envs)
{
	struct dirent *e;
	DIR *d = opendir(xasprintf("%s/%s", home(), dir));

	while (d && (e = readdir(d))) {
		struct image x = { .amd64 = amd64 };
		struct stat st;

		if (*e->d_name == '.')
			continue;
		if (amd64) {
			char *line = read_line(xasprintf("%s/%s/%s", home(), dir, e->d_name));
			if (!line || strncmp(line, "sha256:", 7))
				continue;
			x.id = line + 7;
			image_named(e->d_name, &x.ref);
		} else if (!(x.id = image_named(e->d_name, &x.ref))) {
			continue;
		}
		if (!stat(xasprintf("%s/images/%s/rootfs.ext4", home(), x.id), &st))
			x.size = (long long)st.st_blocks * 512;
		for (int i = 0; i < envs->n; i++) {
			const char *id = env_image(envs->v[i]);
			x.used |= id && !strcmp(id, x.id);
		}
		*all = realloc(*all, (size_t)(*n + 1) * sizeof(**all));
		if (!*all)
			fail("out of memory");
		(*all)[(*n)++] = x;
	}
	if (d)
		closedir(d);
}

struct image *images(int *n)
{
	struct image *all = NULL;
	struct list envs = { 0 };

	*n = 0;
	env_names(&envs);
	images_in("refs", 0, &all, n, &envs);
	images_in("refs-amd64", 1, &all, n, &envs);
	if (*n)
		qsort(all, (size_t)*n, sizeof(*all), by_ref);
	return all;
}

/* "2026-12-08T18:02:12.567Z" as docker shows it, or how long ago that is */
static const char *moment(const char *s, int ago)
{
	struct tm tm = { 0 };
	char at[64];
	const char *rest = s ? strptime(s, "%Y-%m-%dT%H:%M:%S", &tm) : NULL;

	if (!rest)
		return "N/A";
	time_t t = timegm(&tm);
	rest += strcspn(rest, "Z+-");
	int h, m;
	if (*rest != 'Z' && sscanf(rest + 1, "%d:%d", &h, &m) == 2)
		t += (*rest == '-' ? 1 : -1) * (h * 3600 + m * 60);
	if (ago)
		return t <= 0 ? "N/A" : xasprintf("%s ago", span(wall_ms() - t * 1000LL));
	strftime(at, sizeof(at), "%Y-%m-%dT%H:%M:%S%z", localtime(&t));	/* docker: +11:00 */
	size_t n = strlen(at);
	return xasprintf("%.*s:%s", (int)n - 2, at, at + n - 2);
}

/* Where the tag of "host:5000/name:tag" begins; or of "name@sha256:..." */
static size_t name_len(const char *ref)
{
	const char *last = strrchr(ref, '/');

	last = last ? last : ref;
	return (size_t)(last - ref) + strcspn(last, ":@");
}

static const char *const image_fields[][2] = { { "ID", "IMAGE ID" }, { "Repository", "REPOSITORY" }, { "Tag", "TAG" },
	{ "CreatedSince", "CREATED" }, { "CreatedAt", "CREATED AT" }, { "Size", "SIZE" },
	{ "Platform", "PLATFORM" }, { 0 } };

static const char *image_field(const void *of, size_t f, int full)
{
	const struct image *x = of;
	size_t n = name_len(x->ref);

	if (f == 3 || f == 4) {
		struct js *at = js_get(image_config(x->id), "created");
		return moment(at ? at->s : NULL, f == 3);
	}
	switch (f) {
	case 6: return x->amd64 ? "linux/amd64" : "linux/arm64";
	case 0: return full ? xasprintf("sha256:%s", x->id) : xasprintf("%.12s", x->id);
	case 1: return strndup(x->ref, n);
	case 2: return x->ref[n] == ':' ? x->ref + n + 1 : "<none>";
	}
	return room_text(x->size);
}

/* docker's: "name", or "name:tag" */
static int meant(const struct image *x, const char *w)
{
	size_t n = name_len(x->ref);

	if (!strncmp(w, "docker.io/", 10))
		w += strncmp(w, "docker.io/library/", 18) ? 10 : 18;
	return !strcmp(x->ref, w) || (strlen(w) == n && !strncmp(x->ref, w, n));
}

int images_cmd(int argc, char **argv)
{
	int all = 0, quiet = 0, full = 0, n;
	const char *format = NULL;
	struct list filters = { 0 }, lines = { 0 };
	const struct word_opt t[] = { { "all", 'a', &all, 0, 0 }, { "quiet", 'q', &quiet, 0, 0 },
		{ "no-trunc", 0, &full, 0, 0 }, { "format", 0, 0, &format, 0 },
		{ "filter", 'f', 0, 0, &filters }, { 0 } };
	const char *use = "images [-a] [-q] [--no-trunc] [-f FILTER] [--format FORMAT] [NAME[:TAG]]";
	struct list w = word_options(argc, argv, t, use);

	if (w.n > 1)
		fail("usage: linoxs %s", use);
	const char *f = quiet ? "{{.ID}}" : format ? format : "{{.Repository}}:{{.Tag}}\t{{.ID}}\t{{.Size}}";
	struct image *x = images(&n);
	for (int i = 0; i < n && !quiet && !format; i++)	/* amd64 ones there: say which is which */
		if (x[i].amd64) {
			f = "{{.Repository}}:{{.Tag}}\t{{.ID}}\t{{.Size}}\t{{.Platform}}";
			break;
		}
	int table = !strncmp(f, "table ", 6);
	if (table) {
		f += 6;
		add(&lines, fill_in(f, image_fields, image_field, NULL, 0));
	}
	for (int i = 0; i < n; i++) {
		int ok = !w.n || meant(&x[i], w.v[0]), asked = 0, like = 0;

		for (int k = 0; k < filters.n; k++) {
			const char *v = filters.v[k];
			if (!strncmp(v, "reference=", 10)) {
				size_t len = name_len(x[i].ref);
				asked = 1;
				like |= !fnmatch(v + 10, x[i].ref, FNM_PATHNAME) ||
					!fnmatch(v + 10, strndup(x[i].ref, len), FNM_PATHNAME);
			} else if (!strcmp(v, "dangling=true")) {
				ok = 0;		/* what has no name goes at once */
			} else if (strcmp(v, "dangling=false")) {
				fail("--filter %s: only reference= and dangling= here", v);
			}
		}
		if (ok && (!asked || like))
			add(&lines, fill_in(f, image_fields, image_field, &x[i], full));
	}
	if (table || (!quiet && !format))
		columns(&lines);
	else
		for (int i = 0; i < lines.n; i++)
			puts(lines.v[i]);
	return 0;
}

/* ---- history ---- */

struct step { const struct js *h; const char *id; };

static const char *const step_fields[][2] = { { "ID", "IMAGE" }, { "CreatedSince", "CREATED" },
	{ "CreatedBy", "CREATED BY" }, { "Comment", "COMMENT" }, { "CreatedAt", "CREATED AT" }, { 0 } };

static const char *step_field(const void *of, size_t f, int full)
{
	const struct step *s = of;
	static const char *const keys[] = { 0, "created", "created_by", "comment", "created" };
	const struct js *x = f ? js_get(s->h, keys[f]) : NULL;

	if (!f)
		return !s->id ? "<missing>" : full ? xasprintf("sha256:%s", s->id) : xasprintf("%.12s", s->id);
	if (f == 1 || f == 4)
		return moment(x ? x->s : NULL, f == 1);
	if (f == 3)
		return x ? x->s : "";
	char *by = strdup(x && x->s ? x->s : "");
	for (char *p = by; *p; p++)
		if (*p == '\t')
			*p = ' ';
	size_t at = 0, chars = 0, cut = 0;	/* 45 characters, the last of them an ellipsis */
	for (; by[at]; at++)
		if ((by[at] & 0xc0) != 0x80 && ++chars == 45)
			cut = at;
	return full || chars <= 45 ? by : xasprintf("%.*s…", (int)cut, by);
}

int image_history(int argc, char **argv)
{
	int quiet = 0, full = 0;
	const char *format = NULL;
	const struct word_opt t[] = { { "quiet", 'q', &quiet, 0, 0 }, { "no-trunc", 0, &full, 0, 0 },
		{ "format", 0, 0, &format, 0 }, { 0 } };
	const char *use = "history [-q] [--no-trunc] [--format FORMAT] IMAGE";
	struct list w = word_options(argc, argv, t, use), lines = { 0 };

	if (w.n != 1)
		fail("usage: linoxs %s", use);
	const char *id = image_id(w.v[0], NULL);
	if (!id)
		fail("no such image: %s", w.v[0]);
	const char *f = quiet ? "{{.ID}}" : format ? format :
		"table {{.ID}}\t{{.CreatedSince}}\t{{.CreatedBy}}\t{{.Comment}}";
	int table = !strncmp(f, "table ", 6);
	if (table) {
		f += 6;
		add(&lines, fill_in(f, step_fields, step_field, NULL, 0));
	}
	const struct js *h = js_get(image_config(id), "history");
	for (int i = h ? h->n - 1 : -1; i >= 0; i--) {
		struct step s = { h->v[i], i == h->n - 1 ? id : NULL };
		add(&lines, fill_in(f, step_fields, step_field, &s, full));
	}
	if (table)
		columns(&lines);
	else
		for (int i = 0; i < lines.n; i++)
			puts(lines.v[i]);
	return 0;
}

/* ---- rmi, pull ---- */

int image_rm(int argc, char **argv)
{
	int force = 0, bad = 0, n;
	const struct word_opt t[] = { { "force", 'f', &force, 0, 0 }, { 0 } };
	struct list w = word_options(argc, argv, t, "rmi [-f] IMAGE..."), gone = { 0 };

	if (!w.n)
		fail("usage: linoxs rmi [-f] IMAGE...");
	struct image *all = images(&n);
	for (int i = 0; i < w.n; i++) {
		struct list tags = { 0 };
		const char *id = image_id(w.v[i], &tags), *name = NULL;

		/* Given by name, only that name goes; by ID, the image. */
		for (int k = 0; id && k < n; k++)
			if (image_is(all[k].ref, w.v[i]))
				name = all[k].ref;
		if (!id) {
			fprintf(stderr, "linoxs: no such image: %s\n", w.v[i]);
			bad |= !force;		/* as docker */
		} else if (!name && tags.n > 1 && !force) {
			fprintf(stderr, "linoxs: %s has %d names; -f removes them all\n", w.v[i], tags.n);
			bad = 1;
		}
		if (!id || (!name && tags.n > 1 && !force))
			continue;
		for (int k = 0; k < (name ? 1 : tags.n); k++) {
			const char *one = name ? name : tags.v[k];
			int twice = 0;
			for (int j = 0; j < gone.n; j++)
				twice |= !strcmp(gone.v[j], one);
			if (!twice)
				add(&gone, one);
		}
	}
	return gone.n && image_helper("rm", &gone, 0) ? 1 : bad;
}

int image_pull(int argc, char **argv)
{
	int quiet = 0;
	const char *platform = NULL;
	const struct word_opt t[] = { { "quiet", 'q', &quiet, 0, 0 }, { "platform", 0, 0, &platform, 0 }, { 0 } };
	struct list w = word_options(argc, argv, t, "pull [-q] [--platform linux/amd64] IMAGE");

	if (w.n != 1)
		fail("usage: linoxs pull [-q] [--platform linux/amd64] IMAGE");
	struct list a = { 0 };
	if (platform) {		/* linux/amd64: under emulation (decision 0022) */
		add(&a, "--platform");
		add(&a, platform);
	}
	add(&a, w.v[0]);
	int st = image_helper("pull", &a, quiet);
	if (!st && quiet)
		puts(image_full(w.v[0]));
	return st;
}

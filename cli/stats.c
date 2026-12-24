// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs stats, as docker stats. What the programs use, guest/init/own.c says
 * once a second; the CPU is what the whole machine takes from the Mac, its
 * kernel included, as linoxs ls's memory is.
 */
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "env.h"

struct row {
	const char *name, *id;
	int fd;				/* its program's lines, or -1 */
	pid_t child, vm;
	struct buf in;
	int heard;			/* V is filled in */
	unsigned long long v[7];	/* as own.c: memory, free, in, out, read, written, programs */
	unsigned long long cpu, at;	/* the VM's ns, and when that was */
	double share;			/* of one CPU; -1: not known yet */
};

static struct row *rows;
static int nrows;

static const char *const heads[][2] = {
	{ "Container", "CONTAINER" }, { "Name", "NAME" }, { "ID", "CONTAINER ID" }, { "CPUPerc", "CPU %" },
	{ "MemUsage", "MEM USAGE / LIMIT" }, { "MemPerc", "MEM %" }, { "NetIO", "NET I/O" },
	{ "BlockIO", "BLOCK I/O" }, { "PIDs", "PIDS" }, { 0 },
};

/* "1.05kB" or, with 1024, "7.664GiB": docker's ways */
static const char *amount(unsigned long long n, int k)
{
	static const char *const si[] = { "B", "kB", "MB", "GB", "TB", "PB" },
		*const bin[] = { "B", "KiB", "MiB", "GiB", "TiB", "PiB" };
	double d = (double)n;
	int i = 0;

	for (; d >= k && i < 5; i++)
		d /= k;
	return k == 1000 ? xasprintf("%.3g%s", d, si[i]) : xasprintf("%.4g%s", d, bin[i]);
}

static const char *value(const void *of, size_t f, int full)
{
	const struct row *r = of;
	const unsigned long long *v = r->v;
	int off = r->child <= 0;	/* it does not run: docker says zero */

	switch (f) {
	case 0: case 1: return r->name;
	case 2: return full ? r->id : xasprintf("%.12s", r->id);
	case 3: return off ? "0.00%" : r->share < 0 ? "--" : xasprintf("%.2f%%", r->share * 100);
	}
	if (!r->heard && !off)
		return f == 4 || f == 6 || f == 7 ? "-- / --" : "--";
	switch (f) {
	case 4: return xasprintf("%s / %s", amount(v[0] - v[1], 1024), amount(v[0], 1024));
	case 5: return xasprintf("%.2f%%", v[0] ? (double)(v[0] - v[1]) * 100 / (double)v[0] : 0);
	case 6: return xasprintf("%s / %s", amount(v[2], 1000), amount(v[3], 1000));
	case 7: return xasprintf("%s / %s", amount(v[4], 1000), amount(v[5], 1000));
	}
	return xasprintf("%llu", v[6]);
}

static void use_cpu(struct row *r)
{
	static mach_timebase_info_data_t tb;
	struct rusage_info_v4 ru;

	if (!tb.denom)
		mach_timebase_info(&tb);
	if (r->vm <= 0 || proc_pid_rusage(r->vm, RUSAGE_INFO_V4, (rusage_info_t *)&ru))
		return;
	unsigned long long now = mach_absolute_time(), cpu = ru.ri_user_time + ru.ri_system_time;
	if (r->at && now - r->at > 24000000ULL / 4)	/* both in the same ticks */
		r->share = (double)(cpu - r->cpu) / (double)(now - r->at);
	if (!r->at || r->share >= 0) {
		r->cpu = cpu;
		r->at = now;
	}
}

/* Start listening to it, if it runs. */
static void listen_to(struct row *r, int once)
{
	struct ses_info inf;
	int p[2];

	r->fd = -1;
	r->child = 0;
	r->share = -1;
	if (is_paused(r->name) || !env_info(r->name, &inf))
		return;
	r->vm = inf.vm_pid;
	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	fflush(stdout);
	r->child = fork();
	if (!r->child) {
		char *v[] = { "stats", once ? "1" : "0" };

		dup2(p[1], 1);
		dup2(open("/dev/null", O_WRONLY), 2);
		for (int fd = 3; fd < 256; fd++)
			close(fd);
		exit(own_run(r->name, 2, v, 0, 0));
	}
	close(p[1]);
	r->fd = p[0];
	fcntl(r->fd, F_SETFD, FD_CLOEXEC);
	use_cpu(r);
}

static struct row *row(const char *name)
{
	for (int i = 0; i < nrows; i++)
		if (!strcmp(rows[i].name, name))
			return &rows[i];
	rows = realloc(rows, (size_t)(nrows + 1) * sizeof(*rows));
	if (!rows)
		fail("out of memory");
	char *id = read_line(file_of(name, "id"));
	rows[nrows] = (struct row){ .name = strdup(name), .fd = -1 };
	rows[nrows].id = id ? strndup(id, strcspn(id, " ")) : rows[nrows].name;
	return &rows[nrows++];
}

/* What it said; 0: it has ended */
static int hear(struct row *r)
{
	char b[1024], *nl;
	ssize_t n = read(r->fd, b, sizeof(b));

	if (n <= 0)
		return n < 0 && errno == EINTR;
	put(&r->in, b, (size_t)n);
	while ((nl = memchr(r->in.s, '\n', r->in.len))) {
		unsigned long long v[7];
		size_t k = (size_t)(nl + 1 - r->in.s);

		*nl = 0;
		if (sscanf(r->in.s, "%llu %llu %llu %llu %llu %llu %llu", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6) == 7) {
			memcpy(r->v, v, sizeof(v));
			r->heard = 1;
		}
		memmove(r->in.s, nl + 1, r->in.len -= k);
	}
	return 1;
}

static void forget(int i)
{
	if (rows[i].fd >= 0)
		close(rows[i].fd);
	rows[i] = rows[--nrows];
}

static int by_name(const void *a, const void *b)
{
	return strcmp(((const struct row *)a)->name, ((const struct row *)b)->name);
}

int container_stats(int argc, char **argv)
{
	int all = 0, once = 0, full = 0;
	const char *format = NULL;
	const struct word_opt t[] = { { "all", 'a', &all, 0, 0 }, { "no-stream", 0, &once, 0, 0 },
		{ "no-trunc", 0, &full, 0, 0 }, { "format", 0, 0, &format, 0 }, { 0 } };
	struct list given = word_options(argc, argv, t, "stats [-a] [--no-stream] [--no-trunc] [--format FORMAT] [NAME...]");
	int table, screen = isatty(1) && !once;

	if (!format || !strcmp(format, "table"))
		format = "table {{.ID}}\t{{.Name}}\t{{.CPUPerc}}\t{{.MemUsage}}\t{{.MemPerc}}\t{{.NetIO}}\t{{.BlockIO}}\t{{.PIDs}}";
	table = !strncmp(format, "table ", 6);
	format += table ? 6 : 0;
	free(fill_in(format, heads, value, NULL, 0));	/* complains now, if it does */
	signal(SIGCHLD, SIG_IGN);
	for (int i = 0; i < given.n; i++) {
		const char *n = must_find(given.v[i]);
		int had = nrows;
		struct row *r = row(n);
		if (nrows > had)
			listen_to(r, once);
	}

	for (long long next = now_ms() + 1000; ; next += 1000) {
		if (!given.n) {		/* those that run now */
			struct list names = { 0 };
			env_names(&names);
			for (int i = 0; i < names.n; i++) {
				int had = nrows;
				struct row *r;
				if (is_container(names.v[i]) == env_words || (!all && !is_up(names.v[i])))
					continue;
				r = row(names.v[i]);
				if (nrows > had || r->child <= 0)
					listen_to(r, once);
				if (r->child <= 0 && !all)
					nrows--;	/* it is just ending: the last one */
			}
		}
		for (int waits = 1; waits; ) {
			struct pollfd pf[nrows + 1];
			long long left = next - now_ms();

			waits = 0;
			for (int i = 0; i < nrows; i++) {
				pf[i] = (struct pollfd){ .fd = rows[i].fd, .events = POLLIN };
				waits |= rows[i].fd >= 0 && !rows[i].heard;
			}
			/* a second, for the CPU; and the first time until all have answered */
			if (left <= 0 && (!waits || left < -10000))
				break;
			waits = 1;
			if (poll(pf, (nfds_t)nrows, left > 0 ? (int)left : 100) <= 0)
				continue;
			for (int i = nrows - 1; i >= 0; i--)
				if (pf[i].revents && !hear(&rows[i])) {
					close(rows[i].fd);
					rows[i].fd = -1;
					if (once && rows[i].heard)
						continue;	/* it has said all */
					rows[i].child = 0;
					if (!given.n && !all)
						forget(i);
				}
		}

		struct list lines = { 0 };
		if (table)
			add(&lines, fill_in(format, heads, value, NULL, 0));
		qsort(rows, (size_t)nrows, sizeof(*rows), by_name);
		for (int i = 0; i < nrows; i++) {
			use_cpu(&rows[i]);
			add(&lines, fill_in(format, heads, value, &rows[i], full));
		}
		if (screen)
			fputs("\033[H\033[2J", stdout);
		if (table)
			columns(&lines);
		else
			for (int i = 0; i < lines.n; i++)
				puts(lines.v[i]);
		if (fflush(stdout) || once)
			return 0;
	}
}

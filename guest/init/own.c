// SPDX-License-Identifier: GPL-2.0
/*
 * init's own programs, for `linoxs cp` and `linoxs top`: a container need not
 * have tar or ps. A session with SES_OWN runs these instead of a program:
 *
 *   cp-out PATH NAME KIND FOLLOW   PATH as a tar stream, in which it is NAME.
 *                                  KIND f: it must not be a directory, d: it must
 *   cp-in PATH KIND BASE           a tar stream to PATH, which may be a directory
 *                                  to put BASE in. KIND d: a directory, as "."
 *                                  (BASE "": only what is in it), f: one file,
 *                                  t: whatever the user's tar has, into PATH
 *   export                         all files, as a tar stream, without what is
 *                                  mounted there
 *   diff                           what differs from the image, whose layers
 *                                  come as tar streams one after another
 *   top SECONDS                    the processes; SECONDS: the Mac's time zone
 *   programs                       every process: PID PPID BYTES COMMAND, tabs
 *                                  between (linoxs ps --in, the Mac app)
 *   share DIR MODE                 the Mac's folder DIR at DIR, MODE rw or ro
 *                                  (linoxs share; linoxs-vm has been told)
 *
 * tar: ustar with pax headers where those do not do, which is what the Mac's
 * tar reads and writes.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <search.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/mount.h>
#include <sys/vfs.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#include "init.h"

int serve_own;

#define CAPS "security.capability"
#define PAX_CAPS "SCHILY.xattr." CAPS

struct tar {
	char name[100], mode[8], uid[8], gid[8], size[12], mtime[12], sum[8], type, link[100],
	     magic[8], uname[32], gname[32], major[8], minor[8], prefix[155], pad[12];
};

static void no(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void no(const char *fmt, ...)
{
	va_list ap;

	fflush(stdout);
	va_start(ap, fmt);
	fputs("linoxs: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

static char *str(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *str(const char *fmt, ...)
{
	va_list ap;
	char *s;

	va_start(ap, fmt);
	if (vasprintf(&s, fmt, ap) < 0)
		no("out of memory");
	va_end(ap);
	return s;
}

/* ---- out ---- */

static void out(const void *p, size_t n)
{
	if (fwrite(p, 1, n, stdout) != n)
		exit(1);		/* the Mac's side has gone */
}

static void pad(unsigned long long n)
{
	static const char zero[512];

	out(zero, (size_t)(-n & 511));
}

static void header(struct tar *h)
{
	unsigned sum = 0;

	memcpy(h->magic, "ustar\00000", 8);
	memset(h->sum, ' ', 8);
	for (size_t i = 0; i < sizeof(*h); i++)
		sum += ((unsigned char *)h)[i];
	snprintf(h->sum, 8, "%06o", sum);
	out(h, sizeof(*h));
}

struct text { char s[2 * PATH_MAX + 512]; size_t n; };

/* "LENGTH KEY=VALUE\n", where LENGTH counts itself */
static void pax(struct text *x, const char *key, const void *v, size_t n)
{
	size_t rest = strlen(key) + n + 3, len = rest + 1;

	while ((size_t)snprintf(NULL, 0, "%zu", len) + rest != len)
		len = rest + (size_t)snprintf(NULL, 0, "%zu", len);
	if (x->n + len >= sizeof(x->s))
		no("name too long");
	x->n += (size_t)sprintf(x->s + x->n, "%zu %s=", len, key);
	memcpy(x->s + x->n, v, n);
	x->n += n;
	x->s[x->n++] = '\n';
}

static void number(struct text *x, const char *key, char *to, int digits, unsigned long long v)
{
	if (v >> (3 * digits)) {
		char s[32];
		pax(x, key, s, (size_t)sprintf(s, "%llu", v));
		v = 0;
	}
	sprintf(to, "%0*llo", digits, v);
}

static void one(const char *path, const char *name, const struct stat *st, const char *link, int hard)
{
	struct tar h = { 0 };
	struct text x = { .n = 0 };
	char caps[256];
	int dir = S_ISDIR(st->st_mode);
	char *full = dir ? str("%s/", name) : strdup(name);
	ssize_t n = S_ISREG(st->st_mode) && !hard ? lgetxattr(path, CAPS, caps, sizeof(caps)) : -1;

	if (strlen(full) > sizeof(h.name))
		pax(&x, "path", full, strlen(full));
	memcpy(h.name, full, strnlen(full, sizeof(h.name)));
	if (link) {
		if (strlen(link) > sizeof(h.link))
			pax(&x, "linkpath", link, strlen(link));
		memcpy(h.link, link, strnlen(link, sizeof(h.link)));
	}
	if (n > 0)
		pax(&x, PAX_CAPS, caps, (size_t)n);
	sprintf(h.mode, "%07o", st->st_mode & 07777);
	number(&x, "uid", h.uid, 7, st->st_uid);
	number(&x, "gid", h.gid, 7, st->st_gid);
	number(&x, "size", h.size, 11, S_ISREG(st->st_mode) && !hard ? (unsigned long long)st->st_size : 0);
	number(&x, "mtime", h.mtime, 11, st->st_mtime < 0 ? 0 : (unsigned long long)st->st_mtime);
	h.type = hard ? '1' : dir ? '5' : S_ISLNK(st->st_mode) ? '2' : S_ISCHR(st->st_mode) ? '3' :
		 S_ISBLK(st->st_mode) ? '4' : S_ISFIFO(st->st_mode) ? '6' : '0';
	if (h.type == '3' || h.type == '4') {
		sprintf(h.major, "%07o", major(st->st_rdev) & 07777777);
		sprintf(h.minor, "%07o", minor(st->st_rdev) & 07777777);
	}
	if (x.n) {
		struct tar p = { 0 };
		strcpy(p.name, "PaxHeaders/x");
		strcpy(p.mode, "0000644");
		strcpy(p.uid, "0000000");
		strcpy(p.gid, "0000000");
		strcpy(p.mtime, "00000000000");
		snprintf(p.size, sizeof(p.size), "%011o", (unsigned)x.n);
		p.type = 'x';
		header(&p);
		out(x.s, x.n);
		pad(x.n);
	}
	header(&h);
	free(full);
}

static void contents(int fd, const char *path, unsigned long long size)
{
	static char b[1 << 16];
	unsigned long long left = size;

	while (left) {
		ssize_t n = read(fd, b, left < sizeof(b) ? (size_t)left : sizeof(b));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			no("%s: %s", path, strerror(errno));
		if (!n) {		/* shorter than it was: the header has been sent */
			n = left < sizeof(b) ? (ssize_t)left : (ssize_t)sizeof(b);
			memset(b, 0, (size_t)n);
		}
		out(b, (size_t)n);
		left -= (unsigned long long)n;
	}
	pad(size);
}

/* What the kernel makes up is not the container's, as for docker */
static int made_up(const char *path, dev_t above, dev_t dev)
{
	struct statfs f;

	if (above == dev || statfs(path, &f))
		return 0;
	switch ((unsigned long)f.f_type) {
	case 0x9fa0: case 0x62656572: case 0x1cd1: case 0x63677270: case 0x27e0eb: case 0x19800202:
		return 1;	/* proc, sysfs, devpts, cgroup 2 and 1, mqueue */
	}
	return !strcmp(path, "/dev") || !strcmp(path, "//dev");
}

static int exporting;

static struct linked { dev_t dev; ino_t ino; char *name; } *links;
static size_t nlinks;

static void tree(const char *path, const char *name, const struct stat *st)
{
	char link[PATH_MAX];
	struct dirent *e;

	if (S_ISSOCK(st->st_mode))
		return;
	if (S_ISLNK(st->st_mode)) {
		ssize_t n = readlink(path, link, sizeof(link) - 1);
		if (n < 0)
			no("%s: %s", path, strerror(errno));
		link[n] = 0;
		one(path, name, st, link, 0);
		return;
	}
	if (!S_ISDIR(st->st_mode)) {
		if (st->st_nlink > 1) {
			for (size_t i = 0; i < nlinks; i++)
				if (links[i].ino == st->st_ino && links[i].dev == st->st_dev) {
					one(path, name, st, links[i].name, 1);
					return;
				}
			links = realloc(links, (nlinks + 1) * sizeof(*links));
			if (!links)
				no("out of memory");
			links[nlinks++] = (struct linked){ st->st_dev, st->st_ino, strdup(name) };
		}
		int fd = S_ISREG(st->st_mode) ? open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC) : -1;
		if (S_ISREG(st->st_mode) && fd < 0)
			no("%s: %s", path, strerror(errno));
		one(path, name, st, NULL, 0);
		if (fd >= 0) {
			contents(fd, path, (unsigned long long)st->st_size);
			close(fd);
		}
		return;
	}
	if (*name)
		one(path, name, st, NULL, 0);
	/* In order of name, as docker's walk: the same order whatever order the
	 * disk keeps them in, and so the same one of two hard links stored as
	 * the file, the other as a link to it */
	struct dirent **all;
	int count = scandir(path, &all, NULL, alphasort);
	if (count < 0)
		no("%s: %s", path, strerror(errno));
	for (int i = 0; i < count; free(all[i++])) {
		struct stat s;
		e = all[i];
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char *p = str("%s/%s", strcmp(path, "/") ? path : "", e->d_name);
		char *n = str("%s%s%s", name, *name ? "/" : "", e->d_name);
		if (lstat(p, &s)) {
			if (errno != ENOENT)	/* it has just been removed */
				no("%s: %s", p, strerror(errno));
		} else if (exporting && s.st_dev != st->st_dev) {
			if (!S_ISDIR(s.st_mode)) {	/* what docker puts below a file */
				s.st_mode = S_IFREG | 0755;
				s.st_size = 0;
			}
			one(p, n, &s, NULL, 0);
		} else if (S_ISDIR(s.st_mode) && made_up(p, st->st_dev, s.st_dev)) {
			one(p, n, &s, NULL, 0);
		} else {
			tree(p, n, &s);
		}
		free(p);
		free(n);
	}
	free(all);
}

static int cp_out(const char *path, const char *name, char kind, int follow)
{
	struct stat st;

	/* With a slash at the end, lstat follows by itself. */
	if (follow ? stat(path, &st) : lstat(path, &st)) {
		if (errno == ENOENT)
			no("no such file in the container: %s", path);
		no("%s: %s", path, strerror(errno));
	}
	if (kind == 'f' && S_ISDIR(st.st_mode))
		no("cannot copy a directory over a file");
	if (kind == 'd' && !S_ISDIR(st.st_mode))
		no("cannot copy a file there: not an existing directory, or one of its name is there");
	if (S_ISSOCK(st.st_mode))
		no("%s: is a socket", path);
	if (follow && !S_ISDIR(st.st_mode) && !(path = realpath(path, NULL)))
		no("%s", strerror(errno));
	tree(path, name, &st);
	static const char end[1024];
	out(end, sizeof(end));
	if (fflush(stdout))
		return 1;
	return 0;
}

/* ---- in ---- */

static size_t get(void *p, size_t n)
{
	return fread(p, 1, n, stdin);
}

static void skip(unsigned long long n)
{
	static char b[1 << 16];

	while (n) {
		size_t k = n < sizeof(b) ? (size_t)n : sizeof(b);
		if (get(b, k) != k)
			no("the archive ends too early");
		n -= k;
	}
}

static unsigned long long value(const char *f, size_t n)
{
	unsigned long long v = 0;
	size_t i = 0;

	if (f[0] & 0x80) {		/* GNU's, for what is too big */
		v = f[0] & 0x3f;
		for (i = 1; i < n; i++)
			v = v << 8 | (unsigned char)f[i];
		return v;
	}
	while (i < n && f[i] == ' ')
		i++;
	for (; i < n && f[i] >= '0' && f[i] <= '7'; i++)
		v = v * 8 + (unsigned long long)(f[i] - '0');
	return v;
}

/* "./a//b/../c/" -> "a/c"; never climbs above where it begins */
static char *clean(const char *in)
{
	char *to = malloc(strlen(in) + 1);
	size_t n = 0;

	if (!to)
		no("out of memory");
	while (*in) {
		size_t len = strcspn(in, "/");
		if (len == 2 && !strncmp(in, "..", 2)) {
			while (n && to[--n] != '/')
				;
		} else if (len && !(len == 1 && *in == '.')) {
			if (n)
				to[n++] = '/';
			memcpy(to + n, in, len);
			n += len;
		}
		in += len;
		while (*in == '/')
			in++;
	}
	to[n] = 0;
	return to;
}

static struct dir_time { char *path; struct timespec t; } *dirs;
static size_t ndirs;

static void make_parents(char *path)
{
	for (char *s = strchr(path + 1, '/'); s; s = strchr(s + 1, '/')) {
		*s = 0;
		if (mkdir(path, 0755) && errno != EEXIST)
			no("%s: %s", path, strerror(errno));
		*s = '/';
	}
}

struct tar_entry {
	char *name, *link;
	char caps[256];
	size_t ncaps;
	unsigned long long size;
	unsigned uid, gid, mode, major, minor;
	struct timespec t;
	char type;
	int holes;		/* GNU.sparse 1.0, as the Mac's tar writes it: */
	unsigned long long real;	/* the file's size; the data begins with a map */
};

static void write_all(int fd, const char *path, const char *b, size_t n)
{
	while (n) {
		ssize_t k = write(fd, b, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k < 0)
			no("%s: %s", path, strerror(errno));
		b += k;
		n -= (size_t)k;
	}
}

/* The next decimal number of the map, which is in whole blocks */
static unsigned long long map_number(char *block, size_t *at, unsigned long long *left)
{
	unsigned long long v = 0;

	while (1) {
		if (*at == 512) {
			if (*left < 512 || get(block, 512) != 512)
				no("the archive is damaged");
			*left -= 512;
			*at = 0;
		}
		char c = block[(*at)++];
		if (c == '\n')
			return v;
		if (c < '0' || c > '9')
			no("the archive is damaged");
		v = v * 10 + (unsigned long long)(c - '0');
	}
}

static void with_holes(int fd, const char *path, const struct tar_entry *e)
{
	static char b[1 << 16];
	char block[512];
	size_t at = 512;
	unsigned long long left = e->size, n = map_number(block, &at, &left), *map;

	if (n > 1 << 20 || !(map = calloc((size_t)n * 2 + 1, sizeof(*map))))
		no("the archive is damaged");
	for (size_t i = 0; i < n * 2; i++)
		map[i] = map_number(block, &at, &left);
	for (size_t i = 0; i < n; i++) {
		if (map[2 * i + 1] > left)
			no("the archive is damaged");
		if (lseek(fd, (off_t)map[2 * i], SEEK_SET) < 0)
			no("%s: %s", path, strerror(errno));
		for (unsigned long long len = map[2 * i + 1]; len; ) {
			size_t k = len < sizeof(b) ? (size_t)len : sizeof(b);
			if (get(b, k) != k)
				no("the archive ends too early");
			write_all(fd, path, b, k);
			len -= k;
			left -= k;
		}
	}
	free(map);
	skip(left);
	if (ftruncate(fd, (off_t)e->real))
		no("%s: %s", path, strerror(errno));
}

static void place(const struct tar_entry *e, char *path, const char *link)
{
	static char b[1 << 16];
	unsigned long long left = e->size;
	struct stat st;
	int there = !lstat(path, &st), fd = -1, bad = 0, dir = e->type == '5';

	if (there && dir && !S_ISDIR(st.st_mode))
		no("cannot copy a directory over a file: %s", path);
	if (there && !dir && S_ISDIR(st.st_mode))
		no("cannot copy a file over a directory: %s", path);
	if (there && !dir && unlink(path)) {
		/* something is mounted on it: it can only be written to */
		if (errno != EBUSY || e->type != '0' || !S_ISREG(st.st_mode))
			no("%s: %s", path, strerror(errno));
		fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
	}
	switch (e->type) {
	case '0':
		if (fd < 0)
			fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (fd < 0 && errno == ENOENT) {
			make_parents(path);
			fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		}
		bad = fd < 0;
		if (!bad && e->holes) {
			with_holes(fd, path, e);
			left = 0;
		}
		while (left && !bad) {
			size_t k = left < sizeof(b) ? (size_t)left : sizeof(b);
			if (get(b, k) != k)
				no("the archive ends too early");
			write_all(fd, path, b, k);
			left -= k;
		}
		if (fd >= 0 && close(fd))
			bad = 1;
		if (!bad)
			skip(-e->size & 511);
		break;
	case '1': bad = linkat(AT_FDCWD, link, AT_FDCWD, path, 0); break;
	case '2':
		bad = symlink(link, path);
		if (bad && errno == ENOENT) {
			make_parents(path);
			bad = symlink(link, path);
		}
		break;
	case '3': bad = mknod(path, S_IFCHR | 0600, makedev(e->major, e->minor)); break;
	case '4': bad = mknod(path, S_IFBLK | 0600, makedev(e->major, e->minor)); break;
	case '5':
		if (!there) {
			make_parents(path);
			bad = mkdir(path, 0700);
		}
		break;
	case '6': bad = mkfifo(path, 0600); break;
	default: no("%s: a kind of entry that is not known ('%c')", e->name, e->type);
	}
	if (bad)
		no("%s: %s", path, strerror(errno));
	if (e->type == '1')
		return;
	/* Not in a folder shared with the Mac, where all is its user's */
	if (lchown(path, e->uid, e->gid) && errno != EPERM)
		no("%s: %s", path, strerror(errno));
	if (e->type != '2' && chmod(path, e->mode))
		no("%s: %s", path, strerror(errno));
	if (e->ncaps)
		lsetxattr(path, CAPS, e->caps, e->ncaps, 0);
	if (dir) {		/* what goes into it changes its time */
		dirs = realloc(dirs, (ndirs + 1) * sizeof(*dirs));
		if (!dirs)
			no("out of memory");
		dirs[ndirs++] = (struct dir_time){ strdup(path), e->t };
	} else {
		struct timespec t[2] = { e->t, e->t };
		utimensat(AT_FDCWD, path, t, AT_SYMLINK_NOFOLLOW);
	}
}

/* pax headers for the next entry */
static void extra(char *p, size_t len, struct tar_entry *e, int *has_size, int *has_time)
{
	char *real_name = NULL;		/* "path" is one made up, whichever comes first */

	for (char *end = p + len; p < end; ) {
		char *k, *next = p + strtoul(p, &k, 10), *v;

		if (next <= p || next > end || *k != ' ' || next[-1] != '\n' ||
		    !(v = memchr(k, '=', (size_t)(next - k))))
			no("the archive is damaged");
		*v++ = 0;
		next[-1] = 0;
		size_t n = (size_t)(next - 1 - v);
		k++;
		if (!strcmp(k, "path"))
			e->name = strdup(v);
		else if (!strcmp(k, "linkpath"))
			e->link = strdup(v);
		else if (!strcmp(k, "size"))
			e->size = strtoull(v, NULL, 10), *has_size |= 1;
		else if (!strcmp(k, "uid"))
			e->uid = (unsigned)strtoul(v, NULL, 10), *has_size |= 2;
		else if (!strcmp(k, "gid"))
			e->gid = (unsigned)strtoul(v, NULL, 10), *has_size |= 4;
		else if (!strcmp(k, "mtime")) {
			char *dot;
			e->t.tv_sec = strtoll(v, &dot, 10);
			e->t.tv_nsec = 0;
			if (*dot == '.' && *v != '-')
				for (long unit = 100000000; *++dot >= '0' && *dot <= '9' && unit; unit /= 10)
					e->t.tv_nsec += (*dot - '0') * unit;
			*has_time = 1;
		} else if (!strcmp(k, PAX_CAPS) && n <= sizeof(e->caps)) {
			memcpy(e->caps, v, n);
			e->ncaps = n;
		} else if (!strcmp(k, "GNU.sparse.name")) {
			real_name = strdup(v);
		} else if (!strcmp(k, "GNU.sparse.realsize")) {
			e->real = strtoull(v, NULL, 10);
		} else if (!strcmp(k, "GNU.sparse.major") && !strcmp(v, "1")) {
			e->holes = 1;
		} else if (!strncmp(k, "GNU.sparse", 10) && strcmp(k, "GNU.sparse.minor")) {
			no("the archive has a file with holes in an old format, which linoxs cannot unpack");
		}
		p = next;
	}
	if (real_name)
		e->name = real_name;
}

/* The next entry of a tar stream, its data still to come if it has any;
 * 0 at the end of the archive (also at a clean end of input, if ANY). */
static int next_entry(struct tar_entry *e, int any)
{
	struct tar h;
	int has = 0, has_time = 0;

	*e = (struct tar_entry){ 0 };
	for (;;) {
		size_t got = get(&h, sizeof(h));
		if (!got && any)
			return 0;
		if (got != sizeof(h))
			no("%s", got || any ? "the archive ends too early" : "nothing came to copy");
		if (!h.name[0] && !h.sum[0])
			return 0;
		unsigned long long size = value(h.size, sizeof(h.size));
		if (h.type == 'x' || h.type == 'g' || h.type == 'L' || h.type == 'K') {
			char *x = size < 1 << 20 ? malloc((size_t)size + 1) : NULL;
			if (!x || get(x, (size_t)size) != size)
				no("the archive is damaged");
			x[size] = 0;
			skip(-size & 511);
			if (h.type == 'x')
				extra(x, (size_t)size, e, &has, &has_time);
			else if (h.type == 'L')
				e->name = strdup(x);
			else if (h.type == 'K')
				e->link = strdup(x);
			free(x);
			continue;
		}
		if (!e->name)
			e->name = h.prefix[0] && !memcmp(h.magic, "ustar", 6) ?
				str("%.155s/%.100s", h.prefix, h.name) : str("%.100s", h.name);
		if (!e->link)
			e->link = str("%.100s", h.link);
		if (!(has & 1))
			e->size = size;
		if (!(has & 2))
			e->uid = (unsigned)value(h.uid, sizeof(h.uid));
		if (!(has & 4))
			e->gid = (unsigned)value(h.gid, sizeof(h.gid));
		if (!has_time)
			e->t = (struct timespec){ (time_t)value(h.mtime, sizeof(h.mtime)), 0 };
		e->mode = (unsigned)value(h.mode, sizeof(h.mode)) & 07777;
		e->major = (unsigned)value(h.major, sizeof(h.major));
		e->minor = (unsigned)value(h.minor, sizeof(h.minor));
		e->type = h.type == 0 || h.type == '7' ? '0' : h.type;
		if (e->type == '0' && *e->name && e->name[strlen(e->name) - 1] == '/')
			e->type = '5';
		if (e->type != '0' && e->size)	/* a hard link may come with the file */
			skip(e->size + (-e->size & 511));

		return 1;
	}
}

static int cp_in(char *path, char kind, const char *base)
{
	struct tar h;
	struct stat st;
	struct tar_entry e;
	if (*path != '/')
		path = str("/%s", path);
	size_t n = strlen(path);
	int slash = n && (path[n - 1] == '/' || (n > 1 && !strcmp(path + n - 2, "/.")));
	char *to = path;

	if (!stat(path, &st)) {
		if (!(to = realpath(path, NULL)))
			no("%s: %s", path, strerror(errno));
		if (!S_ISDIR(st.st_mode) && kind != 'f')
			no("%s is not a directory", path);
		if (S_ISDIR(st.st_mode) && kind != 't' && *base)
			to = str("%s/%s", strcmp(to, "/") ? to : "", base);
	} else {
		if (errno != ENOENT)
			no("%s: %s", path, strerror(errno));
		if (kind == 't' || (slash && kind == 'f'))
			no("no such directory in the container: %s", path);
		to = strdup(path);
		while ((n = strlen(to)) > 1 && (to[n - 1] == '/' || (n > 1 && !strcmp(to + n - 2, "/."))))
			to[n - 1] = 0;
		char *up = strdup(to), *s = strrchr(up, '/');
		if (s)
			s[s == up] = 0;
		if (stat(up, &st) || !S_ISDIR(st.st_mode))
			no("no such directory in the container: %s", up);
	}

	for (int any = 0; next_entry(&e, any); any = 1) {
		char *in = clean(e.name), *link = e.link;
		char *at = kind == 'f' || !*in ? strdup(to) : str("%s/%s", strcmp(to, "/") ? to : "", in);
		if (e.type == '1')	/* names another entry */
			link = str("%s/%s", strcmp(to, "/") ? to : "", clean(e.link));
		if (*in || kind != 't' || e.type != '5')	/* a tar's "." is not for PATH */
			place(&e, at, link);
		free(at);
		free(in);
	}
	for (size_t i = ndirs; i-- > 0; ) {
		struct timespec t[2] = { dirs[i].t, dirs[i].t };
		utimensat(AT_FDCWD, dirs[i].path, t, AT_SYMLINK_NOFOLLOW);
	}
	while (get(&h, sizeof(h)))	/* tar's padding: else it gets SIGPIPE */
		;
	return 0;
}

/* ---- diff: what differs from the image, as docker's diff shows it ---- */

/*
 * Docker shows what is in a container's own layer. Here a container has a
 * disk of its own, a copy of its image's, so that is compared with the
 * image's layers, applied in order as tar streams on standard input. Changed:
 * another kind, mode, owner or link, a file of another size or time, and a
 * directory with anything changed below it, as docker's layer then has it.
 */
struct img {
	char *path, *link;
	char type, dead, seen;
	unsigned mode, uid, gid;
	unsigned long long size;
	time_t t;
	int layer;
};

static struct img **imgs;
static size_t nimgs;
static void *img_tree, *change_tree;
static struct img **changes;	/* path and, in type, A, C or D */
static size_t nchanges;

static int by_path(const void *a, const void *b)
{
	return strcmp(((const struct img *)a)->path, ((const struct img *)b)->path);
}

static struct img *find_in(void **tree, const char *path)
{
	struct img k = { .path = (char *)path };
	struct img **f = tfind(&k, tree, by_path);

	return f ? *f : NULL;
}

static void *grow(void *p, size_t n, size_t size)
{
	if (!(n & (n - 1)) && !(p = realloc(p, (n ? 2 * n : 16) * size)))
		no("out of memory");
	return p;
}

/* Whiteouts: what earlier layers had at PATH and below it */
static void kill_below(const char *path, int self, int layer)
{
	size_t n = strlen(path);

	for (size_t i = 0; i < nimgs; i++) {
		struct img *m = imgs[i];
		if (m->layer >= layer)
			continue;
		if ((self && !strcmp(m->path, path)) ||
		    (!n || (!strncmp(m->path, path, n) && m->path[n] == '/')))
			m->dead = 1;
	}
}

static void read_image(void)
{
	struct tar_entry e;
	int layer = 0, in_layer = 0;

	for (;;) {
		if (!next_entry(&e, 1)) {
			if (in_layer)
				layer++;
			in_layer = 0;
			if (feof(stdin) || ferror(stdin))
				return;
			continue;
		}
		in_layer = 1;
		if (e.type == '0' && e.size)
			skip(e.size + (-e.size & 511));
		char *p = clean(e.name), *base = strrchr(p, '/');
		base = base ? base + 1 : p;
		if (!strncmp(base, ".wh.", 4)) {
			char *dir = strndup(p, base > p ? (size_t)(base - p - 1) : 0);
			if (!strcmp(base, ".wh..wh..opq"))
				kill_below(dir, 0, layer);
			else
				kill_below(*dir ? str("%s/%s", dir, base + 4) : base + 4, 1, layer);
			continue;
		}
		if (!*p)
			continue;
		struct img *m = find_in(&img_tree, p);
		if (!m) {
			m = calloc(1, sizeof(*m));
			if (!m)
				no("out of memory");
			m->path = p;
			imgs = grow(imgs, nimgs, sizeof(*imgs));
			imgs[nimgs++] = m;
			tsearch(m, &img_tree, by_path);
		}
		m->dead = 0;
		m->layer = layer;
		m->type = e.type;
		m->mode = e.mode;
		m->uid = e.uid;
		m->gid = e.gid;
		m->size = e.holes ? e.real : e.size;
		m->t = e.t.tv_sec;
		m->link = e.link;
		if (e.type == '1') {	/* the same file as another */
			struct img *to = find_in(&img_tree, clean(e.link));
			m->type = '0';
			if (to) {
				m->mode = to->mode;
				m->uid = to->uid;
				m->gid = to->gid;
				m->size = to->size;
				m->t = to->t;
			}
		}
	}
}

static void change(const char *path, char kind)
{
	if (find_in(&change_tree, path))
		return;
	struct img *c = calloc(1, sizeof(*c));
	if (!c || !(c->path = strdup(path)))
		no("out of memory");
	c->type = kind;
	changes = grow(changes, nchanges, sizeof(*changes));
	changes[nchanges++] = c;
	tsearch(c, &change_tree, by_path);
}

static char kind_of(mode_t m)
{
	return S_ISDIR(m) ? '5' : S_ISLNK(m) ? '2' : S_ISCHR(m) ? '3' : S_ISBLK(m) ? '4' : S_ISFIFO(m) ? '6' :
	       S_ISSOCK(m) ? 's' : '0';
}

static int differs(const struct img *m, const char *path, const struct stat *st)
{
	char link[PATH_MAX];

	if (m->type != kind_of(st->st_mode) || m->mode != (st->st_mode & 07777) || m->uid != st->st_uid ||
	    m->gid != st->st_gid)
		return 1;
	if (m->type == '0')
		return m->size != (unsigned long long)st->st_size || m->t != st->st_mtime;
	if (m->type == '2') {
		ssize_t n = readlink(path, link, sizeof(link) - 1);
		return n < 0 || (link[n] = 0, strcmp(link, m->link ? m->link : ""));
	}
	return 0;
}

/* Not the container's own: linoxs writes them, as docker mounts its */
static const char *const not_own[] = { "etc/hosts", "etc/hostname", "etc/resolv.conf", NULL };

static void compare(const char *path, const char *name, const struct stat *st, int mounted)
{
	struct img *m = *name ? find_in(&img_tree, name) : NULL;
	struct dirent *e;

	for (int i = 0; not_own[i]; i++)
		if (!strcmp(name, not_own[i])) {
			if (m)
				m->seen = 1;
			return;
		}
	if (m && !m->dead)
		m->seen = 1;
	if (mounted) {		/* a volume, or what the kernel makes up */
		size_t n = strlen(name);
		for (size_t i = 0; i < nimgs; i++)
			if (!strncmp(imgs[i]->path, name, n) && imgs[i]->path[n] == '/')
				imgs[i]->seen = 1;
		return;
	}
	if (*name && (!m || m->dead))
		change(name, 'A');
	else if (*name && differs(m, path, st))
		change(name, 'C');
	if (!S_ISDIR(st->st_mode))
		return;
	DIR *d = opendir(path);
	if (!d)
		no("%s: %s", path, strerror(errno));
	while ((e = readdir(d))) {
		struct stat s;
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		char *p = str("%s/%s", strcmp(path, "/") ? path : "", e->d_name);
		char *n = str("%s%s%s", name, *name ? "/" : "", e->d_name);
		if (!lstat(p, &s))
			compare(p, n, &s, s.st_dev != st->st_dev || (S_ISDIR(s.st_mode) && made_up(p, st->st_dev, s.st_dev)));
		free(p);
		free(n);
	}
	closedir(d);
}

static int by_change(const void *a, const void *b)
{
	return strcmp((*(struct img *const *)a)->path, (*(struct img *const *)b)->path);
}

static int diff(void)
{
	struct stat st;

	read_image();
	if (lstat("/", &st))
		no("/: %s", strerror(errno));
	compare("/", "", &st, 0);
	for (size_t i = 0; i < nimgs; i++) {	/* gone: only the highest */
		struct img *m = imgs[i], *up;
		if (m->dead || m->seen)
			continue;
		char *s = strrchr(m->path, '/');
		if (s && (up = find_in(&img_tree, strndup(m->path, (size_t)(s - m->path)))) && !up->dead && !up->seen)
			continue;
		change(m->path, 'D');
	}
	for (size_t i = 0, n = nchanges; i < n; i++) {	/* and the directories they are in */
		char *p = strdup(changes[i]->path), *s;
		while ((s = strrchr(p, '/'))) {
			*s = 0;
			change(p, 'C');
		}
		free(p);
	}
	qsort(changes, nchanges, sizeof(*changes), by_change);
	for (size_t i = 0; i < nchanges; i++)
		printf("%c /%s\n", changes[i]->type, changes[i]->path);
	return fflush(stdout) ? 1 : 0;
}

/* ---- top: what ps -ef shows ---- */

static int top(long zone)
{
	struct dirent *e;
	struct timespec up;
	long hz = sysconf(_SC_CLK_TCK);
	time_t now = time(NULL);
	int n;

	clock_gettime(CLOCK_BOOTTIME, &up);
	printf("%-9s%-8s%-8s%-4s%-8s%-9s%-10s%s\n", "UID", "PID", "PPID", "C", "STIME", "TTY", "TIME", "CMD");
	struct dirent **all;
	n = scandir("/proc", &all, NULL, versionsort);
	for (int i = 0; i < n; i++) {
		char b[4096], c, comm[64], who[32], tty[32] = "?", when[16];
		int pid = atoi(all[i]->d_name), ppid, tt;
		unsigned long ut, stt;
		unsigned long long began;
		struct stat st;

		e = all[i];
		if (pid < 1 || (pid == 1 && sysd.state != SYSD_UP) || pid == getpid())
			continue;
		FILE *f = fopen(str("/proc/%s/stat", e->d_name), "r");
		size_t len = f ? fread(b, 1, sizeof(b) - 1, f) : 0;
		if (f)
			fclose(f);
		b[len] = 0;
		char *open = strchr(b, '('), *close = strrchr(b, ')');
		if (!open || !close)
			continue;	/* it has just ended */
		snprintf(comm, sizeof(comm), "%.*s", (int)(close - open - 1), open + 1);
		if (sscanf(close + 1, " %c %d %*d %*d %d %*d %*u %*u %*u %*u %*u %lu %lu %*d %*d %*d %*d %*d %*d %llu",
			   &c, &ppid, &tt, &ut, &stt, &began) != 6 || pid == 2 || ppid == 2)
			continue;
		if (stat(str("/proc/%d", pid), &st))
			continue;
		struct passwd *pw = NULL;	/* getpwuid wants shared libraries */
		f = fopen("/etc/passwd", "r");
		while (f && (pw = fgetpwent(f)) && pw->pw_uid != st.st_uid)
			;
		if (pw && strlen(pw->pw_name) <= 8)
			snprintf(who, sizeof(who), "%s", pw->pw_name);
		else
			snprintf(who, sizeof(who), "%u", st.st_uid);
		if (f)
			fclose(f);
		if (major((unsigned)tt) >= 136 && major((unsigned)tt) < 144)
			snprintf(tty, sizeof(tty), "pts/%u", minor((unsigned)tt));
		else if (tt)
			snprintf(tty, sizeof(tty), "tty");
		long long lived = (long long)up.tv_sec - (long long)(began / (unsigned long long)hz);
		unsigned long used = (ut + stt) / (unsigned long)hz;
		time_t at = now - lived + zone, here = now + zone;
		struct tm a = *gmtime(&at), t = *gmtime(&here);
		strftime(when, sizeof(when), a.tm_yday == t.tm_yday && a.tm_year == t.tm_year ? "%H:%M" : "%b%d", &a);

		f = fopen(str("/proc/%d/cmdline", pid), "r");
		len = f ? fread(b, 1, sizeof(b) - 1, f) : 0;
		if (f)
			fclose(f);
		while (len && !b[len - 1])
			len--;
		b[len] = 0;
		for (size_t k = 0; k < len; k++)
			if (!b[k] || b[k] == '\n')
				b[k] = ' ';
		printf("%-9s%-8d%-8d%-4lld%-8s%-9s%02lu:%02lu:%02lu  ", who, pid, ppid,
		       lived > 0 ? (long long)used * 100 / lived : 0, when, tty, used / 3600, used / 60 % 60, used % 60);
		printf(len ? "%s\n" : c == 'Z' ? "[%s] <defunct>\n" : "[%s]\n", len ? b : comm);
	}
	return fflush(stdout) ? 1 : 0;
}

/* ---- programs: every process, and what it takes ---- */

/* Its own memory, and its part of what it shares: Pss, so that the sum over
 * several counts nothing twice. Not Linux's own threads, nor linoxs's helpers. */
static int programs(void)
{
	char me[PATH_MAX] = "", exe[PATH_MAX], b[4096], l[256];
	struct dirent *e;
	DIR *d = opendir("/proc");

	if (readlink("/proc/self/exe", me, sizeof(me) - 1) < 0)
		me[0] = 0;
	while (d && (e = readdir(d))) {
		int pid = atoi(e->d_name), ppid;
		unsigned long long kb = 0;
		char c, comm[64];

		if (pid < 1 || pid == getpid())
			continue;
		FILE *f = fopen(str("/proc/%d/stat", pid), "r");
		size_t len = f ? fread(b, 1, sizeof(b) - 1, f) : 0;
		if (f)
			fclose(f);
		b[len] = 0;
		char *open = strchr(b, '('), *close = strrchr(b, ')');
		if (!open || !close || sscanf(close + 1, " %c %d", &c, &ppid) != 2 ||
		    c == 'Z' || pid == 2 || ppid == 2)
			continue;
		snprintf(comm, sizeof(comm), "%.*s", (int)(close - open - 1), open + 1);
		ssize_t n = readlink(str("/proc/%d/exe", pid), exe, sizeof(exe) - 1);
		exe[n > 0 ? n : 0] = 0;
		if (*me && !strcmp(exe, me))
			continue;
		f = fopen(str("/proc/%d/smaps_rollup", pid), "r");
		while (f && fgets(l, sizeof(l), f))
			if (sscanf(l, "Pss: %llu", &kb) == 1)
				break;
		if (f)
			fclose(f);
		f = fopen(str("/proc/%d/cmdline", pid), "r");
		len = f ? fread(b, 1, sizeof(b) - 1, f) : 0;
		if (f)
			fclose(f);
		while (len && (!b[len - 1] || b[len - 1] == ' '))
			len--;
		b[len] = 0;
		for (size_t k = 0; k < len; k++)
			if ((unsigned char)b[k] < ' ')
				b[k] = ' ';
		printf("%d\t%d\t%llu\t%s\n", pid, ppid, kb * 1024, len ? b : comm);
	}
	if (d)
		closedir(d);
	return fflush(stdout) ? 1 : 0;
}

/* The first number after WORD at the start of a line of FILE */
static unsigned long long after(const char *file, const char *word)
{
	char b[512];
	unsigned long long v = 0;
	FILE *f = fopen(file, "r");

	while (f && fgets(b, sizeof(b), f))
		if (!strncmp(b, word, strlen(word))) {
			v = strtoull(b + strlen(word), NULL, 10);
			break;
		}
	if (f)
		fclose(f);
	return v;
}

/* For linoxs stats, a line a second, or only one: bytes of memory, and free;
 * received and sent; read from disks and written; and the threads there are. */
static int stats(int once)
{
	for (;;) {
		unsigned long long in = 0, sent = 0, rd = 0, wr = 0, threads = 0, a, b;
		char l[1024], name[32];
		struct dirent *e;
		FILE *f = fopen("/proc/net/dev", "r");

		while (f && fgets(l, sizeof(l), f))
			if (sscanf(l, " %31[^:]: %llu %*u %*u %*u %*u %*u %*u %*u %llu", name, &a, &b) == 3 &&
			    strcmp(name, "lo")) {
				in += a;
				sent += b;
			}
		if (f)
			fclose(f);
		f = fopen("/proc/diskstats", "r");
		while (f && fgets(l, sizeof(l), f))
			if (sscanf(l, " %*u %*u %31s %*u %*u %llu %*u %*u %*u %llu", name, &a, &b) == 3 &&
			    !strncmp(name, "ubd", 3) && strlen(name) == 4) {
				rd += a * 512;
				wr += b * 512;
			}
		if (f)
			fclose(f);
		DIR *d = opendir("/proc");
		while (d && (e = readdir(d))) {
			int pid = atoi(e->d_name);
			char st[40];

			snprintf(st, sizeof(st), "/proc/%d/status", pid);
			if (pid < 1 || pid == 2 || (pid == 1 && sysd.state != SYSD_UP) || pid == getpid() ||
			    after(st, "PPid:") == 2)
				continue;
			threads += after(st, "Threads:");
		}
		if (d)
			closedir(d);
		printf("%llu %llu %llu %llu %llu %llu %llu\n", after("/proc/meminfo", "MemTotal:") * 1024,
		       after("/proc/meminfo", "MemAvailable:") * 1024, in, sent, rd, wr, threads);
		if (fflush(stdout) || once)
			return 0;
		sleep(1);
	}
}

/* hostfs's magic: DIR is one already, or is in one shown at its own path */
#define HOSTFS_MAGIC 0x00c0ffee

static int share(const char *dir, int ro)
{
	struct statfs fs;
	char *p = strdup(dir);

	if (*dir != '/' || !p)
		no("share: %s: not an absolute path", dir);
	if (!statfs(dir, &fs) && fs.f_type == HOSTFS_MAGIC)
		return 0;
	for (char *s = p + 1; ; s++) {		/* its folders, as mkdir -p */
		char c = *s;
		if (c != '/' && c)
			continue;
		*s = 0;
		if (mkdir(p, 0755) && errno != EEXIST)
			no("share: %s: %s", p, strerror(errno));
		*s = c;
		if (!c)
			break;
	}
	if (mount("none", dir, "hostfs", ro ? MS_RDONLY : 0, dir))
		no("share: %s: %s", dir, strerror(errno));
	return 0;
}

void own_program(char **argv)
{
	int n = 0;

	/* Nothing has closed these, as there was no exec: among them is the
	 * other end of our own stdin, which would then never end. */
	for (int fd = 3; fd < 1024; fd++)
		close(fd);
	umask(0);
	if (chdir("/"))
		exit(1);
	while (argv[n])
		n++;
	if (n == 5 && !strcmp(argv[0], "cp-out"))
		exit(cp_out(argv[1], argv[2], argv[3][0], argv[4][0] == '1'));
	if (n == 1 && !strcmp(argv[0], "export")) {
		exporting = 1;
		exit(cp_out("/", "", '-', 0));
	}
	if (n == 4 && !strcmp(argv[0], "cp-in"))
		exit(cp_in(argv[1], argv[2][0], argv[3]));
	if (n == 1 && !strcmp(argv[0], "diff"))
		exit(diff());
	if (n == 2 && !strcmp(argv[0], "top"))
		exit(top(atol(argv[1])));
	if (n == 1 && !strcmp(argv[0], "programs"))
		exit(programs());
	if (n == 3 && !strcmp(argv[0], "share"))
		exit(share(argv[1], !strcmp(argv[2], "ro")));
	if (n == 2 && !strcmp(argv[0], "stats"))
		exit(stats(argv[1][0] == '1'));
	no("%s: this environment was started by another version of linoxs", n ? argv[0] : "");
}

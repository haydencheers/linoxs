// SPDX-License-Identifier: GPL-2.0
/*
 * The Mac paths a machine may reach through hostfs (decision 0023).
 *
 * hostfs takes any Mac path when it is mounted, and root in a machine may
 * mount it. So the boundary is here, in linoxs-vm: a path is reached only if
 * it is in a folder or is a file that the machine was given, from
 *   - its kernel command line: LINOXS_VOL (-v, the working directory of a
 *     run, a program's own folder) and LINOXS_ROOT (--root, read-only);
 *   - LINOXS_GRANT_FD, the keeper's socket, while the machine runs: lines
 *     "+rw PATH" or "+ro PATH", each answered "ok" or "no" (linoxs share,
 *     files opened from the Dock and the Finder).
 * Grants are kept as realpath() gives them. A path is taken as hostfs makes
 * it: a grant's own path and names below it; "." and ".." are refused.
 *
 * So that a symbolic link cannot lead out (one made by the machine itself, or
 * a folder swapped for one while an operation runs), each operation opens its
 * path's folder with O_NOFOLLOW_ANY, which refuses a link anywhere in it, and
 * acts on the last name relative to that (hostfs.c).
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "internal.h"

struct grant {
	char *path;
	size_t len;
	int file;	/* one file: it, and its folder only to be looked at */
	int ro;
};

static struct grant *grants;
static int ngrants;
static pthread_rwlock_t lock = PTHREAD_RWLOCK_INITIALIZER;

static int add_grant(const char *path, int file, int ro)
{
	char *real = realpath(path, NULL);

	if (!real)
		return 0;
	pthread_rwlock_wrlock(&lock);
	for (int i = 0; i < ngrants; i++)
		if (!strcmp(grants[i].path, real) && grants[i].file == file && grants[i].ro == ro) {
			pthread_rwlock_unlock(&lock);
			free(real);
			return 1;	/* there already */
		}
	struct grant *g = realloc(grants, (size_t)(ngrants + 1) * sizeof(*g));
	if (g) {
		grants = g;
		grants[ngrants++] = (struct grant){ real, strlen(real), file, ro };
	} else {
		free(real);
	}
	pthread_rwlock_unlock(&lock);
	return g != NULL;
}

static int hexval(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
	       c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* One item of a list as the CLI's put_list writes it: %XX for what is special */
static char *decode(const char *s, size_t len)
{
	char *out = malloc(len + 1), *o = out;

	if (!out)
		return NULL;
	for (size_t i = 0; i < len; i++) {
		if (s[i] == '%' && i + 2 < len &&
		    hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
			*o++ = (char)(hexval(s[i + 1]) << 4 | hexval(s[i + 2]));
			i += 2;
		} else {
			*o++ = s[i];
		}
	}
	*o = 0;
	return out;
}

/* LINOXS_VOL's items: HOST:GUEST[:OPTIONS], HOST "tmpfs" or "@VOLUME" or a path */
static void from_volume(const char *item)
{
	const char *c = strchr(item, ':');

	if (*item != '/' || !c)
		return;
	char *host = strndup(item, (size_t)(c - item));
	const char *opts = strchr(c + 1, ':');
	int file = 0, ro = 0;
	if (opts) {
		char *o = strdup(opts + 1), *w, *p = o;
		while ((w = strsep(&p, ",")))
			file |= !strcmp(w, "file"), ro |= !strcmp(w, "ro");
		free(o);
	}
	add_grant(host, file, ro);
	free(host);
}

static void each_item(const char *list, void (*f)(const char *))
{
	while (*list) {
		size_t n = strcspn(list, ",");
		char *item = decode(list, n);
		if (item)
			f(item);
		free(item);
		list += n + (list[n] == ',');
	}
}

static void from_root(const char *item)
{
	add_grant(item, 0, 1);
}

static void *serve(void *arg)
{
	FILE *f = fdopen((int)(long)arg, "r+");
	char line[PATH_MAX + 8];

	if (!f)
		return NULL;
	setvbuf(f, NULL, _IOLBF, 0);
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		int ok = 0;
		if ((!strncmp(line, "+rw ", 4) || !strncmp(line, "+ro ", 4)) && line[4] == '/') {
			ok = add_grant(line + 4, 0, line[2] == 'o');
		}
		fputs(ok ? "ok\n" : "no\n", f);
	}
	fclose(f);
	return NULL;
}

void hostfs_grants(int argc, char **argv)
{
	for (int i = 0; i < argc; i++) {
		if (!strncmp(argv[i], "LINOXS_VOL=", 11))
			each_item(argv[i] + 11, from_volume);
		else if (!strncmp(argv[i], "LINOXS_ROOT=", 12))
			each_item(argv[i] + 12, from_root);
	}
	const char *e = getenv("LINOXS_GRANT_FD");
	pthread_t t;
	if (e && *e && !pthread_create(&t, NULL, serve, (void *)(long)atoi(e)))
		pthread_detach(t);
}

/*
 * May PATH be reached, WRITE: 1 to change it, 2 to list it? 0, with the path
 * to use in OUT (PATH_MAX bytes), or -errno (Linux's). With it, use calls
 * that refuse a symbolic link anywhere in the path (O_NOFOLLOW_ANY,
 * AT_SYMLINK_NOFOLLOW_ANY, RENAME_NOFOLLOW_ANY). *ROOT_OUT: it is a grant
 * itself.
 */
int hostfs_allow(const char *path, int write, char *out, int *root_out)
{
	/* hostfs's kernel half puts "/" before the mount's own path: match
	 * with repeated slashes as one */
	char *flat = out;
	size_t k = 0;
	for (const char *p = path; *p; p++) {
		if (*p == '/' && k && flat[k - 1] == '/')
			continue;
		if (k + 1 >= PATH_MAX)
			return -LINUX_ENAMETOOLONG;
		flat[k++] = *p;
	}
	flat[k] = 0;
	path = flat;

	int found = 0, at_root = 0, refused = -LINUX_EACCES;

	if (*path != '/')
		return -LINUX_EACCES;
	for (const char *p = path; *p;) {	/* no "." or ".." to climb with */
		while (*p == '/')
			p++;
		size_t n = strcspn(p, "/");
		if ((n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.'))
			return -LINUX_EACCES;
		p += n;
	}
	size_t len = strlen(path);
	while (len > 1 && path[len - 1] == '/')
		len--;
	/* The first grant that allows it: there may be several for a path */
	pthread_rwlock_rdlock(&lock);
	for (int i = 0; i < ngrants && !found; i++) {
		const struct grant *c = &grants[i];
		int root, only_look = 0;
		if (len == c->len && !strncmp(path, c->path, len)) {
			root = !c->file;		/* a file: from its folder */
		} else if (!c->file && len > c->len && !strncmp(path, c->path, c->len) &&
			   (path[c->len] == '/' || c->len == 1)) {
			root = 0;
		} else if (c->file) {
			const char *slash = strrchr(c->path, '/');
			size_t dl = slash == c->path ? 1 : (size_t)(slash - c->path);
			if (len != dl || strncmp(path, c->path, dl))
				continue;
			root = only_look = 1;		/* its folder: only looked at */
		} else {
			continue;
		}
		if (write == 1 && only_look)
			continue;
		if (write == 2 && only_look)		/* not listed */
			continue;
		if (write == 1 && c->ro) {
			refused = -LINUX_EROFS;
			continue;
		}
		found = 1;
		at_root = root;
	}
	pthread_rwlock_unlock(&lock);
	if (!found)
		return refused;
	if (root_out)
		*root_out = at_root;
	return 0;
}

/*
 * For the calls that have no such flag: as hostfs_allow, and *DFD its folder
 * (or the grant itself, *NAME then "."), opened with O_NOFOLLOW_ANY, *NAME
 * its last part, in OUT. Close *DFD after.
 */
int hostfs_reach(const char *path, int write, char *out, int *dfd, const char **name)
{
	int at_root, e = hostfs_allow(path, write, out, &at_root);

	*dfd = -1;
	if (e)
		return e;
	path = out;
	size_t len = strlen(path);
	while (len > 1 && path[len - 1] == '/')
		len--;
	char dir[PATH_MAX];
	if (at_root) {
		if (len >= sizeof(dir))
			return -LINUX_ENAMETOOLONG;
		memcpy(dir, path, len);
		dir[len] = 0;
		*name = ".";
	} else {
		const char *last = path + len;
		while (last > path && last[-1] != '/')
			last--;
		size_t dl = (size_t)(last - path);
		while (dl > 1 && path[dl - 1] == '/')
			dl--;
		if (dl >= sizeof(dir))
			return -LINUX_ENAMETOOLONG;
		memcpy(dir, path, dl);
		dir[dl] = 0;
		out[len] = 0;			/* "name/": the name */
		*name = last;
	}
	*dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW_ANY | O_CLOEXEC);
	return *dfd < 0 ? NEG_ERRNO() : 0;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs copy, backup and restore: an environment under another name, or in
 * a file (plan D.5).
 *
 * A backup is a .tar.gz of the environment's files, the image's settings and
 * create's options included. macOS's tar packs and unpacks it and keeps the
 * disk's holes. The gzip part is done here: tar reports success for a damaged
 * file, and compresses with one CPU. Each block is a gzip member of its own,
 * with its own checksum; any gzip reads them one after another.
 */
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include "cli.h"

#define BLOCK (4 << 20)

static char *part;		/* a half-written backup, removed if we fail */

static void remove_part(void)
{
	if (part)
		unlink(part);
}

static void write_all(int fd, const void *p, size_t n, const char *what)
{
	for (const char *c = p; n; ) {
		ssize_t w = write(fd, c, n);
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0)
			fail("%s: %s", what, strerror(errno));
		c += w;
		n -= (size_t)w;
	}
}

/* Up to N bytes; less only at the end. */
static size_t read_all(int fd, void *p, size_t n, const char *what)
{
	size_t got = 0;

	while (got < n) {
		ssize_t r = read(fd, (char *)p + got, n - got);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			fail("%s: %s", what, strerror(errno));
		if (!r)
			break;
		got += (size_t)r;
	}
	return got;
}

/* Start tar with its standard output (or input) on a pipe; returns our end. */
static int tar(char **argv, int its_fd, pid_t *pid)
{
	int p[2];

	if (pipe(p) || (*pid = fork()) < 0)
		fail("tar: %s", strerror(errno));
	if (!*pid) {
		signal(SIGINT, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		dup2(p[its_fd], its_fd);
		close(p[0]);
		close(p[1]);
		setenv("COPYFILE_DISABLE", "1", 1);
		execv("/usr/bin/tar", argv);
		_exit(127);
	}
	close(p[its_fd]);
	fcntl(p[!its_fd], F_SETFD, FD_CLOEXEC);
	return p[!its_fd];
}

static int tar_status(pid_t pid)
{
	int status;

	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	return status;
}

static size_t gzip_block(unsigned char *in, size_t n, unsigned char *out, size_t room)
{
	z_stream z = { .next_in = in, .avail_in = (uInt)n, .next_out = out, .avail_out = (uInt)room };

	if (deflateInit2(&z, 1, Z_DEFLATED, 15 + 16, 9, Z_DEFAULT_STRATEGY) != Z_OK)
		return 0;
	int r = deflate(&z, Z_FINISH);
	deflateEnd(&z);
	return r == Z_STREAM_END ? z.total_out : 0;
}

static long long gzip_all(int in, int out, const char *file)
{
	size_t ncpu = (size_t)sysconf(_SC_NPROCESSORS_ONLN), room = compressBound(BLOCK) + 64;
	size_t *len = calloc(ncpu, sizeof(*len)), got;
	unsigned char *a = malloc(ncpu * BLOCK), *b = malloc(ncpu * room);
	long long total = 0;

	if (!len || !a || !b)
		fail("out of memory");
	do {
		got = read_all(in, a, ncpu * BLOCK, "tar");
		size_t blocks = (got + BLOCK - 1) / BLOCK;
		dispatch_apply(blocks, DISPATCH_APPLY_AUTO, ^(size_t i) {
			size_t n = i + 1 < blocks ? BLOCK : got - i * BLOCK;
			len[i] = gzip_block(a + i * BLOCK, n, b + i * room, room);
		});
		for (size_t i = 0; i < blocks; i++) {
			if (!len[i])
				fail("%s: compressing failed", file);
			write_all(out, b + i * room, len[i], file);
			total += (long long)len[i];
		}
	} while (got == ncpu * BLOCK);
	return total;
}

/* Write to tar. If tar has ended, perhaps because of damaged data, the rest
 * of the file is still to be checked: returns -1, which takes everything. */
static int give(int out, const unsigned char *p, size_t n)
{
	while (out >= 0 && n) {
		ssize_t w = write(out, p, n);
		if (w < 0 && errno == EPIPE)
			return -1;
		if (w < 0 && errno != EINTR)
			fail("tar: %s", strerror(errno));
		if (w > 0) {
			p += w;
			n -= (size_t)w;
		}
	}
	return out;
}

/* Every member's checksum and length are checked by inflate. Returns what is
 * wrong with the file, or NULL. */
static const char *gunzip_all(int in, int out, const char *file)
{
	static unsigned char a[1 << 20], b[1 << 20];
	z_stream z = { 0 };
	int r = Z_STREAM_END;

	if (inflateInit2(&z, 15 + 16) != Z_OK)
		fail("out of memory");
	while ((z.avail_in = (uInt)read_all(in, a, sizeof(a), file))) {
		z.next_in = a;
		while (z.avail_in) {
			if (r == Z_STREAM_END)
				inflateReset(&z);
			z.next_out = b;
			z.avail_out = sizeof(b);
			r = inflate(&z, Z_NO_FLUSH);
			if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR)
				return "is damaged, or not a backup";
			out = give(out, b, sizeof(b) - z.avail_out);
		}
		/* output that did not fit in b comes with the next input, if any */
	}
	while (r == Z_OK) {
		z.next_out = b;
		z.avail_out = sizeof(b);
		r = inflate(&z, Z_NO_FLUSH);
		out = give(out, b, sizeof(b) - z.avail_out);
	}
	if (r != Z_STREAM_END)
		return "is incomplete";
	inflateEnd(&z);
	return NULL;
}

/* Clones of all of NAME's files in a new directory. It must not run: its
 * last changes may still be in the guest's memory. */
static char *clone_env(const char *name)
{
	int l = env_lock(name);
	char *tmp = env_new_dir();

	for (int i = 0; env_files[i]; i++) {
		char *from = xasprintf("%s/envs/%s/%s", home(), name, env_files[i]);
		if (clonefile(from, xasprintf("%s/%s", tmp, env_files[i]), 0) && errno != ENOENT)
			fail("%s: %s", from, strerror(errno));
	}
	close(l);
	return tmp;
}

/* Say which folders and volumes the environment in DIR uses. */
static void say_volumes(const char *dir, const char *what)
{
	struct list o = { 0 };
	FILE *f = fopen(xasprintf("%s/options", dir), "r");
	char *line = NULL;
	size_t room = 0;
	ssize_t n;

	while (f && (n = getline(&line, &room, f)) > 0) {
		line[n - (line[n - 1] == '\n')] = 0;
		add(&o, strdup(line));
	}
	if (f)
		fclose(f);
	for (int i = 0; i + 1 < o.n; i++)
		if (!strcmp(o.v[i], "-v"))
			fprintf(stderr, "linoxs: %s: %s\n", what, o.v[++i]);
}

int env_copy(int argc, char **argv)
{
	if (argc != 2)
		fail("usage: linoxs copy NAME NEWNAME");
	env_free_name(argv[1]);
	/* A clone takes no room, but after it neither can change a block
	 * without: the first one might not even start. */
	char *left;
	if (nearly_full(&left))
		fail("copying %s: %s (%s left)", argv[0], strerror(ENOSPC), left);
	env_named(clone_env(argv[0]), argv[1]);
	fprintf(stderr, "linoxs: copied %s to %s\n", argv[0], argv[1]);
	return 0;
}

int env_backup(int argc, char **argv)
{
	if (argc != 2)
		fail("usage: linoxs backup NAME FILE");
	const char *file = argv[1];
	int out = 1, to_stdout = !strcmp(file, "-");
	struct stat st;

	if (to_stdout && isatty(1))
		fail("a backup is not for a terminal");
	if (!to_stdout && !lstat(file, &st))
		fail("%s already exists", file);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);	/* ends tar, and we clean up */
	char *tmp = clone_env(argv[0]);
	if (!to_stdout) {
		char *p = xasprintf("%s.part-%d", file, (int)getpid());
		out = open(p, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (out < 0)
			fail("%s: %s", p, strerror(errno));
		part = p;
		atexit(remove_part);
	}

	char *a[32] = { "tar", "-c", "--format", "pax", "--no-xattrs", "--no-acls",
			"--no-fflags", "-f", "-", "-C", tmp };
	int n = 11;
	for (int i = 0; env_files[i]; i++)
		if (!access(xasprintf("%s/%s", tmp, env_files[i]), F_OK))
			a[n++] = (char *)env_files[i];
	pid_t pid;
	int in = tar(a, 1, &pid);
	long long size = gzip_all(in, out, file);
	if (tar_status(pid))
		fail("packing %s failed; no backup was made", argv[0]);
	if (!to_stdout) {
		if (fsync(out) || close(out))
			fail("%s: %s", file, strerror(errno));
		if (renamex_np(part, file, RENAME_EXCL))
			fail("%s: %s", file, strerror(errno));
		part = NULL;
	}
	say_volumes(tmp, "not in the backup");
	fprintf(stderr, "linoxs: saved %s (%s)\n", argv[0], size_text(size));
	return 0;
}

int env_restore(int argc, char **argv)
{
	if (argc != 2)
		fail("usage: linoxs restore FILE NAME");
	const char *file = argv[0], *name = argv[1];
	int in = strcmp(file, "-") ? open(file, O_RDONLY | O_CLOEXEC) : 0;
	struct dirent *e;

	env_free_name(name);
	if (in < 0)
		fail("%s: %s", file, strerror(errno));
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	char *tmp = env_new_dir();
	/* tar refuses paths with ".." and does not write through links */
	char *a[] = { "tar", "-x", "--no-same-permissions", "--no-xattrs", "--no-acls",
		      "--no-fflags", "-f", "-", "-C", tmp, NULL };
	pid_t pid;
	int out = tar(a, 0, &pid);
	const char *bad = gunzip_all(in, out, file);
	if (bad) {	/* before tar complains about what it got */
		kill(pid, SIGKILL);
		tar_status(pid);
		fail("%s %s", file, bad);
	}
	close(out);
	if (tar_status(pid))
		fail("unpacking %s failed", file);

	/* Nothing but an environment's files. The image's name is packed last. */
	DIR *d = opendir(tmp);
	while (d && (e = readdir(d))) {
		struct stat st;
		char *p = xasprintf("%s/%s", tmp, e->d_name);
		int i = 0;

		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		while (env_files[i] && strcmp(env_files[i], e->d_name))
			i++;
		if (!env_files[i] || lstat(p, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
		    chmod(p, i ? 0644 : 0600))
			fail("%s is not a backup of an environment", file);
	}
	if (d)
		closedir(d);
	if (access(xasprintf("%s/disk.ext4", tmp), F_OK) || access(xasprintf("%s/image", tmp), F_OK))
		fail("%s is not a backup of an environment", file);
	env_named(tmp, name);
	fprintf(stderr, "linoxs: restored %s\n", name);
	say_volumes(xasprintf("%s/envs/%s", home(), name), "it uses this folder or volume");
	return 0;
}

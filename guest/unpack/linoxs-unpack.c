// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-unpack: turns container image layers into an ext4 filesystem.
 * Runs inside a linoxs guest, started by linoxs-image (decision 0007):
 *
 *   linoxs-unpack DEVICE LIST BLOBDIR
 *
 * makes an ext4 filesystem on DEVICE and applies the layers named in LIST
 * (one file name in BLOBDIR per line, lowest layer first): tar, plain or
 * compressed with anything libarchive reads (gzip, zstd, ...).
 *
 * Layer rules (OCI image spec, "Layer Filesystem Changeset"):
 *   DIR/.wh.NAME       removes NAME, as the lower layers left it, from DIR
 *   DIR/.wh..wh..opq   hides everything the lower layers have in DIR
 *   an entry replaces what is at its path, unless both are directories
 *
 * Extraction happens chrooted into the new filesystem, so "..", absolute
 * names and symlinks in a layer cannot lead outside the image.
 */
#define _GNU_SOURCE
#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <search.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("linoxs-unpack: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

/* Paths this layer has written: an opaque marker must not remove them. */
static void *seen;

static int cmp(const void *a, const void *b)
{
	return strcmp(a, b);
}

static void remember(const char *path)
{
	char *p = strdup(path);

	/* the parents too: they hold something from this layer */
	while (1) {
		char *k = strdup(p), **r = tsearch(k, &seen, cmp), *s;
		if (!r)
			die("out of memory");
		if (*r != k) {
			free(k);	/* known, and so are its parents */
			break;
		}
		s = strrchr(p, '/');
		if (!s)
			break;
		*s = 0;
	}
	free(p);
}

static int rm_one(const char *path, const struct stat *st, int type, struct FTW *f)
{
	(void)st; (void)type; (void)f;
	return remove(path);
}

static void remove_tree(const char *path)
{
	if (nftw(path, rm_one, 64, FTW_DEPTH | FTW_PHYS | FTW_MOUNT) && errno != ENOENT)
		die("remove %s: %s", path, strerror(errno));
}

/* Remove what lower layers put in DIR. */
static void make_opaque(const char *dir)
{
	DIR *d = opendir(*dir ? dir : ".");
	struct dirent *e;

	if (!d)
		return;
	while ((e = readdir(d))) {
		char *p;
		struct stat st;
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		if (asprintf(&p, "%s%s%s", dir, *dir ? "/" : "", e->d_name) < 0)
			die("out of memory");
		if (!tfind(p, &seen, cmp))
			remove_tree(p);
		else if (!lstat(p, &st) && S_ISDIR(st.st_mode))
			make_opaque(p);
		free(p);
	}
	closedir(d);
}

/* "./a//b/../c/" -> "a/c"; never climbs above the root. */
static char *clean(const char *in)
{
	char *out = malloc(strlen(in) + 1);
	size_t n = 0;

	if (!out)
		die("out of memory");
	while (*in) {
		size_t len = strcspn(in, "/");
		if (len == 2 && !strncmp(in, "..", 2)) {
			while (n && out[--n] != '/')
				;
		} else if (len && !(len == 1 && *in == '.')) {
			if (n)
				out[n++] = '/';
			memcpy(out + n, in, len);
			n += len;
		}
		in += len;
		while (*in == '/')
			in++;
	}
	out[n] = 0;
	return out;
}

/* Directory times, set once the layer is complete: adding and removing
 * entries changes them, and libarchive skips directories that a lower
 * layer already made. */
static struct dir_time { char *path; struct timespec t; } *dirs;
static size_t ndirs;

static void later(const char *path, struct archive_entry *e)
{
	dirs = realloc(dirs, (ndirs + 1) * sizeof(*dirs));
	if (!dirs)
		die("out of memory");
	dirs[ndirs].path = strdup(path);
	dirs[ndirs].t.tv_sec = archive_entry_mtime(e);
	dirs[ndirs++].t.tv_nsec = archive_entry_mtime_nsec(e);
}

static void set_dir_times(void)
{
	for (size_t i = 0; i < ndirs; i++) {
		struct timespec t[2] = { dirs[i].t, dirs[i].t };
		struct stat st;
		/* it may have been replaced later in the layer */
		if (!lstat(dirs[i].path, &st) && S_ISDIR(st.st_mode) &&
		    utimensat(AT_FDCWD, dirs[i].path, t, AT_SYMLINK_NOFOLLOW))
			die("%s: %s", dirs[i].path, strerror(errno));
		free(dirs[i].path);
	}
	free(dirs);
	dirs = NULL;
	ndirs = 0;
}

static void apply_layer(int fd, const char *name)
{
	struct archive *in = archive_read_new(), *out = archive_write_disk_new();
	struct archive_entry *e;
	int r;

	archive_read_support_filter_all(in);
	archive_read_support_format_tar(in);
	archive_read_support_format_empty(in);
	archive_write_disk_set_options(out, ARCHIVE_EXTRACT_OWNER | ARCHIVE_EXTRACT_PERM |
		ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_XATTR | ARCHIVE_EXTRACT_ACL |
		ARCHIVE_EXTRACT_UNLINK);
	if (archive_read_open_fd(in, fd, 1 << 18) != ARCHIVE_OK)
		die("%s: %s", name, archive_error_string(in));

	while ((r = archive_read_next_header(in, &e)) != ARCHIVE_EOF) {
		if (r < ARCHIVE_WARN)
			die("%s: %s", name, archive_error_string(in));
		char *path = clean(archive_entry_pathname(e));
		char *base = strrchr(path, '/');
		base = base ? base + 1 : path;

		if (!strncmp(base, ".wh.", 4)) {
			char *what = strdup(base + 4);
			*base = 0;
			if (base > path)
				base[-1] = 0;
			if (!strcmp(what, ".wh..opq")) {
				make_opaque(path);
			} else if (strncmp(what, ".wh.", 4) && *what &&
				   strcmp(what, ".") && strcmp(what, "..")) {
				char *victim;
				if (asprintf(&victim, "%s%s%s", path, *path ? "/" : "", what) < 0)
					die("out of memory");
				remove_tree(victim);
				free(victim);
			}	/* other .wh..wh.* names are aufs metadata */
			free(what);
			free(path);
			continue;
		}

		int is_dir = archive_entry_filetype(e) == AE_IFDIR &&
			     !archive_entry_hardlink(e);
		struct stat st;
		if (!*path) {	/* the root directory itself */
			if (is_dir && (chown(".", archive_entry_uid(e), archive_entry_gid(e)) ||
				       chmod(".", archive_entry_perm(e))))
				die("/: %s", strerror(errno));
			if (is_dir)
				later(".", e);
			free(path);
			continue;
		}
		if (!lstat(path, &st) && !(S_ISDIR(st.st_mode) && is_dir))
			remove_tree(path);
		remember(path);
		if (is_dir)
			later(path, e);
		archive_entry_set_pathname(e, path);
		if (archive_entry_hardlink(e)) {
			char *target = clean(archive_entry_hardlink(e));
			archive_entry_set_hardlink(e, target);
			free(target);
		}
		r = archive_read_extract2(in, e, out);
		if (r < ARCHIVE_WARN)
			die("%s: %s: %s", name, path, archive_error_string(in));
		if (r != ARCHIVE_OK)
			fprintf(stderr, "linoxs-unpack: warning: %s: %s\n", path,
				archive_error_string(in));
		free(path);
	}
	if (archive_write_free(out) != ARCHIVE_OK)	/* sets directory modes */
		die("%s: finishing failed", name);
	set_dir_times();
	archive_read_free(in);
	tdestroy(seen, free);
	seen = NULL;
}

/* Run a disk tool; what it prints is shown only if it fails ("Nothing to
 * do!" says nothing to someone who typed `linoxs create`). */
static void tool(const char *path, char *const *argv)
{
	FILE *said = tmpfile();
	char buf[4096];
	size_t n;
	int st;
	pid_t pid = fork();

	if (pid == 0) {
		if (said) {
			dup2(fileno(said), 1);
			dup2(fileno(said), 2);
		}
		execv(path, argv);
		die("%s: %s", path, strerror(errno));
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid || st) {
		if (said) {
			rewind(said);
			while ((n = fread(buf, 1, sizeof(buf), said)) > 0)
				fwrite(buf, 1, n, stderr);
		}
		die("%s failed", argv[0]);
	}
	if (said)
		fclose(said);
}

/*
 * linoxs-unpack --writable DEVICE: turn a copy of an image's filesystem into
 * an environment's disk (decision 0008): fill the device, if it is larger,
 * and add a journal, so that a VM that is killed leaves it consistent.
 */
static int make_writable(char *dev)
{
	/* -f: do not insist on e2fsck first; the image was never mounted
	 * writable since it was made */
	tool("/usr/sbin/resize2fs", (char *[]){ "resize2fs", "-f", dev, NULL });
	tool("/usr/sbin/tune2fs", (char *[]){ "tune2fs", "-J", "size=64", dev, NULL });
	int fd = open(dev, O_RDWR);
	if (fd < 0 || fsync(fd) || close(fd))
		die("%s: %s", dev, strerror(errno));
	return 0;
}

/* linoxs-unpack --volume DEVICE: an empty filesystem with a journal, for a
 * named volume (decision 0010). lost+found goes: databases want an empty
 * directory, and e2fsck makes it again when it needs one. */
static int make_volume(char *dev)
{
	tool("/usr/sbin/mke2fs", (char *[]){ "mke2fs", "-q", "-F", "-t", "ext4", "-b", "4096",
		"-m", "0", "-J", "size=64", "-E",
		"lazy_itable_init=1,lazy_journal_init=1,nodiscard", dev, NULL });
	mkdir("/mnt", 0755);
	if (mount(dev, "/mnt", "ext4", 0, "noinit_itable") || rmdir("/mnt/lost+found") || umount("/mnt"))
		die("%s: %s", dev, strerror(errno));
	return 0;
}

int main(int argc, char **argv)
{
	char line[512], *names[512];
	int fds[512], n = 0, st;

	if (argc == 3 && !strcmp(argv[1], "--writable"))
		return make_writable(argv[2]);
	if (argc == 3 && !strcmp(argv[1], "--volume"))
		return make_volume(argv[2]);
	if (argc != 4)
		die("usage: linoxs-unpack DEVICE LIST BLOBDIR");
	FILE *f = fopen(argv[2], "r");
	if (!f)
		die("%s: %s", argv[2], strerror(errno));
	while (fgets(line, sizeof(line), f)) {
		char *p;
		line[strcspn(line, "\n")] = 0;
		if (!*line)
			continue;
		if (n == 512)
			die("more than 512 layers");
		if (asprintf(&p, "%s/%s", argv[3], line) < 0)
			die("out of memory");
		fds[n] = open(p, O_RDONLY | O_CLOEXEC);
		if (fds[n] < 0)
			die("%s: %s", p, strerror(errno));
		names[n++] = strdup(line);
	}
	fclose(f);

	/* No journal: the filesystem is written once, here, and then only
	 * mounted read-only. The inode tables stay sparse on the Mac. */
	pid_t pid = fork();
	if (pid == 0) {
		execl("/usr/sbin/mke2fs", "mke2fs", "-q", "-F", "-t", "ext4", "-b", "4096",
		      "-m", "0", "-O", "^has_journal", "-E",
		      "lazy_itable_init=1,nodiscard", argv[1], (char *)NULL);
		die("mke2fs: %s", strerror(errno));
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid || st)
		die("mke2fs failed");

	mkdir("/mnt", 0755);
	if (mount(argv[1], "/mnt", "ext4", MS_NOATIME, NULL))
		die("mount %s: %s", argv[1], strerror(errno));
	if (rmdir("/mnt/lost+found"))
		die("lost+found: %s", strerror(errno));
	umask(0);
	pid = fork();	/* the chroot is the child's, so that we can unmount */
	if (pid == 0) {
		if (chroot("/mnt") || chdir("/"))
			die("chroot: %s", strerror(errno));
		for (int i = 0; i < n; i++)
			apply_layer(fds[i], names[i]);
		exit(0);
	}
	if (pid < 0 || waitpid(pid, &st, 0) != pid || st)
		die("unpacking failed");
	if (umount("/mnt"))
		die("umount: %s", strerror(errno));
	int fd = open(argv[1], O_RDWR);
	if (fd < 0 || fsync(fd) || close(fd))
		die("%s: %s", argv[1], strerror(errno));
	return 0;
}

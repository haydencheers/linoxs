// SPDX-License-Identifier: GPL-2.0
/*
 * Named volumes (decision 0010). A new one starts with what the image has at
 * the place where it is mounted, as in docker: databases expect their
 * directory with its owner. A copy that was cut short is made again.
 */
#define _GNU_SOURCE
#include <sys/ioctl.h>
#include <linux/fs.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "init.h"

#define MAX_VOLUMES 15
#define COPYING "trusted.linoxs.copying"

static struct {
	char dev[32], at[32];
	int fd;			/* its root, for the end: paths are gone then */
} vols[MAX_VOLUMES];
static int nvols;

/*
 * Mount a disk that keeps its changes. noinit_itable: do not fill the Mac's
 * sparse file with zeros; discard: give deleted files' space back to it.
 * What was being written when a VM was killed, or when the Mac's disk was
 * full, belongs to no file afterwards, so deleting never gives it back: after
 * such an end, all unused space goes back once.
 */
void mount_disk(const char *dev, const char *at)
{
	unsigned char sb[104] = { 0 };
	int fd = open(dev, O_RDONLY | O_CLOEXEC);
	int unclean = fd >= 0 && pread(fd, sb, sizeof(sb), 1024) == sizeof(sb) &&
		      (sb[96] & 4);	/* s_feature_incompat: needs recovery */

	if (fd >= 0)
		close(fd);
	must_mount(dev, at, "ext4", 0, "noinit_itable,discard");
	if (!unclean)
		return;
	struct fstrim_range all = { .len = ~0ULL };
	fd = open(at, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd >= 0) {
		ioctl(fd, FITRIM, &all);	/* without it the space only stays used */
		close(fd);
	}
}

/* Files with several names, so that a copy has them as one file too. */
static struct link { dev_t dev; ino_t ino; char *path; } *links;
static int nlinks;

static int dir_empty(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	int n = 0;

	if (!d)
		return 0;
	while ((e = readdir(d)))
		n += strcmp(e->d_name, ".") && strcmp(e->d_name, "..");
	closedir(d);
	return !n;
}

static int wipe(const char *path, int top)
{
	DIR *d = opendir(path);
	struct dirent *e;
	char sub[PATH_MAX];
	int bad = !d;

	while (d && (e = readdir(d))) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		if (snprintf(sub, sizeof(sub), "%s/%s", path, e->d_name) >= (int)sizeof(sub))
			bad = 1;
		else if (unlink(sub))
			bad |= errno != EISDIR || wipe(sub, 0);
	}
	if (d)
		closedir(d);
	return bad || (!top && rmdir(path));
}

/* Owner, mode, attributes and times; the owner first, as chown clears bits. */
static int same_meta(const char *from, const char *to, const struct stat *st)
{
	struct timespec t[2] = { st->st_atim, st->st_mtim };
	char names[4096], value[65536];
	ssize_t n;

	if (lchown(to, st->st_uid, st->st_gid))
		return -1;
	n = llistxattr(from, names, sizeof(names));
	for (char *a = names; n > 0 && a < names + n; a += strlen(a) + 1) {
		ssize_t len = lgetxattr(from, a, value, sizeof(value));
		if (len < 0 || lsetxattr(to, a, value, (size_t)len, 0))
			return -1;
	}
	if (!S_ISLNK(st->st_mode) && chmod(to, st->st_mode & 07777))
		return -1;
	return utimensat(AT_FDCWD, to, t, AT_SYMLINK_NOFOLLOW);
}

static int copy_data(const char *from, const char *to)
{
	static char buf[1 << 18];
	int in = open(from, O_RDONLY | O_CLOEXEC), out = -1, bad = 1;
	ssize_t n;

	if (in >= 0)
		out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (out >= 0) {
		while ((n = read(in, buf, sizeof(buf))) > 0)
			for (ssize_t o = 0, w; o < n; o += w)
				if ((w = write(out, buf + o, (size_t)(n - o))) < 0)
					goto out;
		bad = n < 0;
	}
out:
	if (in >= 0)
		close(in);
	if (out >= 0 && close(out))
		bad = 1;
	return bad;
}

/* -1 with a message. FROM is a directory; TO is there already. */
static int copy_tree(const char *from, const char *to)
{
	char a[PATH_MAX], b[PATH_MAX], target[PATH_MAX];
	struct dirent *e;
	struct stat st;
	DIR *d = opendir(from);

	if (!d || lstat(from, &st)) {
		fprintf(stderr, "linoxs: %s: %s\n", from, strerror(errno));
		return -1;
	}
	while ((e = readdir(d))) {
		struct stat s;
		int bad = 0, k;

		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		if (snprintf(a, sizeof(a), "%s/%s", from, e->d_name) >= (int)sizeof(a) ||
		    snprintf(b, sizeof(b), "%s/%s", to, e->d_name) >= (int)sizeof(b)) {
			errno = ENAMETOOLONG;
			goto fail;
		}
		if (lstat(a, &s))
			goto fail;
		if (S_ISDIR(s.st_mode)) {
			if (mkdir(b, 0700))
				goto fail;
			if (copy_tree(a, b)) {
				closedir(d);
				return -1;
			}
			continue;
		}
		if (s.st_nlink > 1) {
			for (k = 0; k < nlinks; k++)
				if (links[k].ino == s.st_ino && links[k].dev == s.st_dev)
					break;
			if (k < nlinks) {
				if (link(links[k].path, b))
					goto fail;
				continue;
			}
			links = realloc(links, (size_t)(nlinks + 1) * sizeof(*links));
			if (!links)
				goto fail;
			links[nlinks++] = (struct link){ s.st_dev, s.st_ino, strdup(b) };
		}
		if (S_ISREG(s.st_mode)) {
			bad = copy_data(a, b);
		} else if (S_ISLNK(s.st_mode)) {
			ssize_t n = readlink(a, target, sizeof(target) - 1);
			if (n >= 0)
				target[n] = 0;
			bad = n < 0 || symlink(target, b);
		} else if (!S_ISSOCK(s.st_mode)) {
			bad = mknod(b, s.st_mode, s.st_rdev);
		} else {
			continue;
		}
		if (bad || same_meta(a, b, &s))
			goto fail;
	}
	closedir(d);
	if (same_meta(from, to, &st)) {	/* last: the copying changed its time */
		fprintf(stderr, "linoxs: %s: %s\n", to, strerror(errno));
		return -1;
	}
	return 0;
fail:
	fprintf(stderr, "linoxs: copying %s to the new volume: %s\n", a, strerror(errno));
	closedir(d);
	return -1;
}

/* Mount DEV, once; returns where, outside the program's sight. */
static const char *attach(const char *dev)
{
	int i;

	for (i = 0; i < nvols; i++)
		if (!strcmp(vols[i].dev, dev))
			return vols[i].at;
	if (i == MAX_VOLUMES)
		die("too many volumes");
	snprintf(vols[i].dev, sizeof(vols[i].dev), "%s", dev);
	snprintf(vols[i].at, sizeof(vols[i].at), "/volumes/%d", i);
	mkdir("/volumes", 0700);
	mkdir(vols[i].at, 0700);
	mount_disk(dev, vols[i].at);
	vols[i].fd = open(vols[i].at, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (vols[i].fd < 0)
		die("%s: %s", vols[i].at, strerror(errno));
	nvols++;
	return vols[i].at;
}

/* Mount the volume on DEV at DST, a directory of the new root. */
void mount_volume(const char *dev, const char *dst, int ro, int nocopy)
{
	const char *at = attach(dev);

	if (getxattr(at, COPYING, NULL, 0) >= 0 && wipe(at, 1))
		die("the volume for %s: an unfinished copy cannot be removed: %s",
		    dst + strlen("/newroot"), strerror(errno));
	if (!nocopy && dir_empty(at)) {
		if (setxattr(at, COPYING, "1", 1, 0))
			die("%s: %s", at, strerror(errno));
		if (copy_tree(dst, at))
			die("the volume for %s could not be filled from the image",
			    dst + strlen("/newroot"));
		sync();		/* the files before the mark that they are all there */
		removexattr(at, COPYING);
	}
	must_mount(at, dst, NULL, MS_BIND, NULL);
	if (ro)
		must_mount(NULL, dst, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL);
}

/* Leave the volumes clean. Every process must be able to end for that. */
void volumes_down(void)
{
	if (!nvols)
		return;
	kill(-1, SIGKILL);
	while (waitpid(-1, NULL, 0) > 0 || errno == EINTR)
		;
	for (int i = 0; i < nvols; i++)
		if (fchdir(vols[i].fd) || mount(NULL, ".", NULL, MS_REMOUNT | MS_RDONLY, NULL))
			fprintf(stderr, "linoxs: a volume could not be unmounted cleanly "
				"(%s); it is checked at the next start\n", strerror(errno));
	nvols = 0;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * The disk of a new environment, from one that was prepared before.
 *
 * An image's disk gets a journal and room to grow in a VM (linoxs-unpack
 * --writable). The first one is kept with the image, as writable-1.ext4, and the
 * next are clones of it. But a clone shares its blocks, and on a full Mac a
 * shared block cannot be changed. For a file that is an error for its program;
 * for the journal and the like Linux gives up the whole filesystem, and may not
 * mount it again. So each clone writes those blocks over itself, which makes
 * them its own: all that preparing has changed. writable-1.own lists them.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/clonefile.h>
#include <sys/stat.h>
#include <unistd.h>

#include "env.h"

#define PART (1 << 20)
#define BLOCK 4096

struct range { int64_t at, len; };

/* What READY has that IMAGE has not, also where IMAGE has nothing (a hole) */
static int compare(int ready, int image, struct buf *out)
{
	static char a[PART], b[PART];
	struct range r = { 0 };
	off_t at = 0, end, has = 0, has_end = 0;	/* HAS: IMAGE's next data */

	while ((at = lseek(ready, at, SEEK_DATA)) >= 0) {
		end = lseek(ready, at, SEEK_HOLE);
		at -= at % BLOCK;
		for (ssize_t n; at < end; at += n) {
			n = pread(ready, a, PART, at);
			if (n <= 0 || pread(image, b, (size_t)n, at) != n)
				return -1;
			for (ssize_t i = 0; i < n; i += BLOCK) {
				size_t k = n - i < BLOCK ? (size_t)(n - i) : BLOCK;
				while (has >= 0 && has_end <= at + i) {
					has = lseek(image, at + i, SEEK_DATA);
					if (has < 0 && errno != ENXIO)
						return -1;
					if (has >= 0)
						has_end = lseek(image, has, SEEK_HOLE);
				}
				if (has >= 0 && has < at + i + (off_t)k && !memcmp(a + i, b + i, k))
					continue;
				if (r.len && r.at + r.len == at + i) {
					r.len += (int64_t)k;
					continue;
				}
				if (r.len)
					put(out, &r, sizeof(r));
				r = (struct range){ at + i, (int64_t)k };
			}
		}
	}
	if (errno != ENXIO)
		return -1;
	if (r.len)
		put(out, &r, sizeof(r));
	return 0;
}

static int load(const char *path, struct buf *out)
{
	char part[4096];
	ssize_t n;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	while ((n = read(fd, part, sizeof(part))) > 0)
		put(out, part, (size_t)n);
	close(fd);
	return n < 0 || out->len % sizeof(struct range) ? -1 : 0;
}

static void store(const char *path, const struct buf *b)
{
	char *next = xasprintf("%s.%d", path, (int)getpid());
	int fd = open(next, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0444);
	int bad = fd < 0 || write(fd, b->s, b->len) != (ssize_t)b->len || fcntl(fd, F_FULLFSYNC);

	if (fd >= 0)
		close(fd);
	if (bad || rename(next, path))	/* the next one finds out again */
		unlink(next);
}

/* Make DISK from the prepared one of the image in IMG, if there is one. */
int ready_clone(const char *img, const char *disk)
{
	return !clonefile(xasprintf("%s/writable-1.ext4", img), disk, 0);
}

/* DISK has just been prepared: keep a clone for the next. On the SSD first: a
 * clone of what a power cut then loses would be wrong for ever. If anything
 * fails, the next one tries. */
void ready_keep(const char *img, const char *disk)
{
	int fd = open(disk, O_RDONLY | O_CLOEXEC);

	if (fd >= 0 && !fcntl(fd, F_FULLFSYNC) && !fchmod(fd, 0444)) {
		/* all or nothing; another may have been first */
		clonefile(disk, xasprintf("%s/writable-1.ext4", img), 0);
		fchmod(fd, 0600);
	}
	if (fd >= 0)
		close(fd);
}

/* DISK, which nobody uses yet, shares blocks with the prepared one: see above */
void ready_own(const char *img, const char *disk)
{
	static char part[PART];
	char *list = xasprintf("%s/writable-1.own", img);
	struct buf b = { 0 };
	int fd, bad = 0;

	if (load(list, &b)) {
		int ready = open(xasprintf("%s/writable-1.ext4", img), O_RDONLY | O_CLOEXEC);
		int image = open(xasprintf("%s/rootfs.ext4", img), O_RDONLY | O_CLOEXEC);
		if (ready < 0)
			return;		/* not kept: nothing is shared with it */
		b.len = 0;
		if (image < 0 || compare(ready, image, &b))
			fail("%s: %s", img, strerror(errno));
		close(ready);
		close(image);
		store(list, &b);
	}
	fd = open(disk, O_RDWR | O_CLOEXEC);
	for (size_t i = 0; i < b.len / sizeof(struct range) && fd >= 0 && !bad; i++) {
		struct range r;
		memcpy(&r, b.s + i * sizeof(r), sizeof(r));
		while (r.len > 0 && !bad) {
			size_t n = r.len < PART ? (size_t)r.len : PART;
			bad = pread(fd, part, n, r.at) != (ssize_t)n || pwrite(fd, part, n, r.at) != (ssize_t)n;
			r.at += (int64_t)n;
			r.len -= (int64_t)n;
		}
	}
	if (fd < 0 || bad || close(fd))
		fail("%s: %s", disk, strerror(errno));
	free(b.s);
}

// SPDX-License-Identifier: GPL-2.0
/*
 * hostfs, host half: fs/hostfs/hostfs_user.c (Copyright (C) 2000 - 2007
 * Jeff Dike) ported to Darwin. The kernel half, hostfs_kern.c, is unchanged
 * and calls these through the downcall table (contract version 3).
 *
 * Darwin differences:
 * - directory positions: hostfs_readdir opens a new stream on every call,
 *   and Darwin's telldir() cookies only mean something to the stream that
 *   made them (a foreign one makes seekdir() a no-op, so the listing starts
 *   over forever). The position is the entry index instead: seek_dir(n)
 *   rewinds and skips n entries. The kernel keeps a stream open between
 *   calls and seeks only when the program does, so deleting what has been
 *   listed (rm -r) skips nothing (decision 0023);
 * - only the paths the machine was given are reached, and no symbolic link
 *   anywhere in them is followed (grant.c, decision 0023);
 * - no statx: lstat/fstat, with st_birthtimespec as btime;
 * - renameat2 flags map to renamex_np (RENAME_EXCL, RENAME_SWAP);
 * - utimensat/futimens keep nanoseconds, which utimes() dropped;
 * - owners: only root may give a file away on macOS, and we are not. What
 *   chown asks for is kept in an extended attribute and shown from then on;
 *   the flag UF_NODUMP, which comes with every stat, says that there is one;
 * - errno values are Linux ones (NEG_ERRNO).
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/xattr.h>
#include <unistd.h>

#include "internal.h"

static void stat_to_hostfs(const struct stat *st, struct hostfs_stat *p)
{
	p->ino = st->st_ino;
	p->mode = st->st_mode;
	p->nlink = st->st_nlink;
	p->uid = st->st_uid;
	p->gid = st->st_gid;
	p->size = (unsigned long long)st->st_size;
	p->atime.tv_sec = st->st_atimespec.tv_sec;
	p->atime.tv_nsec = st->st_atimespec.tv_nsec;
	p->mtime.tv_sec = st->st_mtimespec.tv_sec;
	p->mtime.tv_nsec = st->st_mtimespec.tv_nsec;
	p->ctime.tv_sec = st->st_ctimespec.tv_sec;
	p->ctime.tv_nsec = st->st_ctimespec.tv_nsec;
	p->btime.tv_sec = st->st_birthtimespec.tv_sec;
	p->btime.tv_nsec = st->st_birthtimespec.tv_nsec;
	p->blksize = (unsigned int)st->st_blksize;
	p->blocks = (unsigned long long)st->st_blocks;
	p->rdev.maj = major(st->st_rdev);
	p->rdev.min = minor(st->st_rdev);
	p->dev.maj = major(st->st_dev);
	p->dev.min = minor(st->st_dev);
}

#define OWNER "dev.linoxs.owner"	/* "UID:GID" */

/*
 * Every path is one the machine was given (grant.c), and is used with calls
 * that refuse a symbolic link anywhere in it: ALLOW declares P, the path to
 * use, or returns why not. REACH, for the few calls with no such flag,
 * declares DFD, its folder opened so, and NAME, its last part (DFD must be
 * closed).
 */
#define ALLOW(path, write, p)							\
	char p[PATH_MAX];							\
	do {									\
		int e_ = hostfs_allow(path, write, p, NULL);			\
		if (e_)								\
			return e_;						\
	} while (0)
#define REACH(path, write, dfd, name)						\
	char name##_buf[PATH_MAX];						\
	int dfd;								\
	const char *name;							\
	do {									\
		int e_ = hostfs_reach(path, write, name##_buf, &dfd, &name);	\
		if (e_)								\
			return e_;						\
	} while (0)

#define NO_LINKS AT_SYMLINK_NOFOLLOW_ANY

/* P itself, also if it is a link, for its extended attributes */
static int open_self(const char *p)
{
	return open(p, O_RDONLY | O_SYMLINK | O_NOFOLLOW_ANY | O_NONBLOCK | O_CLOEXEC);
}

/* The owner that Linux shall see, if it is not macOS's */
static void owner(const char *p, int fd, struct stat *st)
{
	char b[32];
	unsigned int u, g;
	ssize_t n;
	int own = -1;

	if (!(st->st_flags & UF_NODUMP))
		return;
	if (fd < 0 && (fd = own = open_self(p)) < 0)
		return;
	n = fgetxattr(fd, OWNER, b, sizeof(b) - 1, 0, 0);
	if (own >= 0)
		close(own);
	if (n <= 0)
		return;
	b[n] = 0;
	if (sscanf(b, "%u:%u", &u, &g) == 2) {
		st->st_uid = u;
		st->st_gid = g;
	}
}

static int set_owner(const char *p, int fd, int has_uid, uid_t uid, int has_gid, gid_t gid)
{
	struct stat st, now;
	char b[32];
	int r, locked, own = -1;

	if (fd < 0 && (fd = own = open_self(p)) < 0)
		return NEG_ERRNO();
	if (fstat(fd, &st)) {
		r = NEG_ERRNO();
		goto out;
	}
	now = st;
	owner(p, fd, &now);
	if (!has_uid)
		uid = now.st_uid;
	if (!has_gid)
		gid = now.st_gid;
	r = 0;
	if (uid == now.st_uid && gid == now.st_gid)
		goto out;
	r = -LINUX_EPERM;
	if (st.st_uid != geteuid())	/* not ours to give */
		goto out;
	snprintf(b, sizeof(b), "%u:%u", uid, gid);
	/* macOS wants write permission for this, also of the owner */
	locked = !(st.st_mode & S_IWUSR) && !S_ISLNK(st.st_mode);
	if (locked && fchmod(fd, (st.st_mode & 07777) | S_IWUSR)) {
		r = NEG_ERRNO();
		goto out;
	}
	r = fsetxattr(fd, OWNER, b, strlen(b), 0, 0);
	if (!r && !(st.st_flags & UF_NODUMP))
		r = fchflags(fd, st.st_flags | UF_NODUMP);
	r = r ? NEG_ERRNO() : 0;
	if (locked)
		(void)fchmod(fd, st.st_mode & 07777);
	if (r == -LINUX_EACCES)
		r = -LINUX_EPERM;
out:
	if (own >= 0)
		close(own);
	return r;
}

int stat_file(const char *path, struct hostfs_stat *p, int fd)
{
	struct stat st;

	if (fd >= 0) {		/* opened through hostfs_reach */
		if (fstat(fd, &st) < 0)
			return NEG_ERRNO();
		owner(NULL, fd, &st);
		stat_to_hostfs(&st, p);
		return 0;
	}
	ALLOW(path, 0, q);
	if (fstatat(AT_FDCWD, q, &st, NO_LINKS) < 0)
		return NEG_ERRNO();
	owner(q, -1, &st);
	stat_to_hostfs(&st, p);
	return 0;
}

int access_file(char *path, int r, int w, int x)
{
	int mode = (r ? R_OK : 0) | (w ? W_OK : 0) | (x ? X_OK : 0);

	ALLOW(path, w, p);
	if (!faccessat(AT_FDCWD, p, mode, NO_LINKS))
		return 0;
	int e = NEG_ERRNO();
	struct stat st;			/* as Linux: links are not checked */
	return e == -linoxs_errno(ELOOP) && !fstatat(AT_FDCWD, p, &st, NO_LINKS) &&
	       S_ISLNK(st.st_mode) ? 0 : e;
}

int open_file(char *path, int r, int w, int append)
{
	int mode, fd;

	if (r && !w)
		mode = O_RDONLY;
	else if (!r && w)
		mode = O_WRONLY;
	else if (r && w)
		mode = O_RDWR;
	else
		linoxs_up->panic_str("Impossible mode in open_file");
	if (append)
		mode |= O_APPEND;
	ALLOW(path, w, p);
	fd = open(p, mode | O_NOFOLLOW_ANY | O_CLOEXEC);
	return fd < 0 ? NEG_ERRNO() : fd;
}

struct hdir {
	DIR *dir;
	unsigned long long index;	/* entries read so far */
	int drives;			/* /Volumes: only the Finder's drives */
};

void *open_dir(char *path, int *err_out)
{
	char p[PATH_MAX];
	int fd;
	struct hdir *h;

	*err_out = -hostfs_allow(path, 2, p, NULL);
	if (*err_out)
		return NULL;
	fd = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW_ANY | O_CLOEXEC);
	if (fd < 0) {
		*err_out = linoxs_errno(errno);
		return NULL;
	}
	h = malloc(sizeof(*h));
	if (!h) {
		close(fd);
		*err_out = LINUX_ENOMEM;
		return NULL;
	}
	h->dir = fdopendir(fd);
	if (!h->dir) {
		*err_out = linoxs_errno(errno);
		close(fd);
		free(h);
		return NULL;
	}
	h->index = 0;
	h->drives = hostfs_drives_listed(p);
	*err_out = 0;
	return h;
}

void seek_dir(void *stream, unsigned long long pos)
{
	struct hdir *h = stream;

	if (pos < h->index) {
		rewinddir(h->dir);
		h->index = 0;
	}
	while (h->index < pos && readdir(h->dir))
		h->index++;
}

char *read_dir(void *stream, unsigned long long *pos_out,
	       unsigned long long *ino_out, int *len_out,
	       unsigned int *type_out)
{
	struct hdir *h = stream;
	struct dirent *ent;

	do {			/* what is hidden still counts for positions */
		ent = readdir(h->dir);
		if (!ent)
			return NULL;
		h->index++;
	} while (h->drives && strcmp(ent->d_name, ".") && strcmp(ent->d_name, "..") &&
		 !hostfs_drive_shown(ent->d_name, ent->d_namlen));
	*len_out = ent->d_namlen;
	*ino_out = ent->d_ino;
	*type_out = ent->d_type;	/* DT_* values are the same as Linux's */
	*pos_out = h->index;
	return ent->d_name;
}

int read_file(int fd, unsigned long long *offset, char *buf, int len)
{
	ssize_t n = pread(fd, buf, (size_t)len, (off_t)*offset);

	if (n < 0)
		return NEG_ERRNO();
	*offset += (unsigned long long)n;
	return (int)n;
}

int write_file(int fd, unsigned long long *offset, const char *buf, int len)
{
	ssize_t n = pwrite(fd, buf, (size_t)len, (off_t)*offset);

	if (n < 0)
		return NEG_ERRNO();
	*offset += (unsigned long long)n;
	return (int)n;
}

int lseek_file(int fd, long long offset, int whence)
{
	/* SEEK_SET/CUR/END are 0/1/2 on both; hostfs uses no others */
	return lseek(fd, offset, whence) < 0 ? NEG_ERRNO() : 0;
}

int fsync_file(int fd, int datasync)
{
	(void)datasync;
	return fsync(fd) ? NEG_ERRNO() : 0;
}

int replace_file(int oldfd, int fd)
{
	return dup2(oldfd, fd) < 0 ? NEG_ERRNO() : fd;
}

void close_file(void *stream)
{
	close(*(int *)stream);
}

void close_dir(void *stream)
{
	struct hdir *h = stream;

	closedir(h->dir);
	free(h);
}

int file_create(char *path, int mode)
{
	ALLOW(path, 1, p);
	int fd = open(p, O_CREAT | O_RDWR | O_NOFOLLOW_ANY | O_CLOEXEC, mode);
	return fd < 0 ? NEG_ERRNO() : fd;
}

static int do_set_attr(const char *p, struct hostfs_iattr *attrs, int fd)
{
	unsigned int v = attrs->ia_valid;
	int err;

	if (v & LINUX_ATTR_MODE) {
		if (fd >= 0 ? fchmod(fd, attrs->ia_mode) : fchmodat(AT_FDCWD, p, attrs->ia_mode, NO_LINKS))
			return NEG_ERRNO();
	}
	if (v & (LINUX_ATTR_UID | LINUX_ATTR_GID)) {
		err = set_owner(p, fd, !!(v & LINUX_ATTR_UID), attrs->ia_uid,
				!!(v & LINUX_ATTR_GID), attrs->ia_gid);
		if (err)
			return err;
	}
	if (v & LINUX_ATTR_SIZE) {
		int t = fd >= 0 ? fd : open(p, O_WRONLY | O_NOFOLLOW_ANY | O_CLOEXEC);
		err = t < 0 || ftruncate(t, attrs->ia_size) ? NEG_ERRNO() : 0;
		if (t >= 0 && t != fd)
			close(t);
		if (err)
			return err;
	}
	if (v & (LINUX_ATTR_ATIME_SET | LINUX_ATTR_MTIME_SET)) {
		struct timespec ts[2] = { { 0, UTIME_OMIT }, { 0, UTIME_OMIT } };
		if (v & LINUX_ATTR_ATIME_SET) {
			ts[0].tv_sec = attrs->ia_atime.tv_sec;
			ts[0].tv_nsec = attrs->ia_atime.tv_nsec;
		}
		if (v & LINUX_ATTR_MTIME_SET) {
			ts[1].tv_sec = attrs->ia_mtime.tv_sec;
			ts[1].tv_nsec = attrs->ia_mtime.tv_nsec;
		}
		if (fd >= 0 ? futimens(fd, ts) : utimensat(AT_FDCWD, p, ts, NO_LINKS))
			return NEG_ERRNO();
	}
	/* Note: ctime is not handled (as upstream) */
	if (v & (LINUX_ATTR_ATIME | LINUX_ATTR_MTIME)) {
		struct stat st;
		if (fd >= 0 ? fstat(fd, &st) : fstatat(AT_FDCWD, p, &st, NO_LINKS))
			return NEG_ERRNO();
		attrs->ia_atime.tv_sec = st.st_atimespec.tv_sec;
		attrs->ia_atime.tv_nsec = st.st_atimespec.tv_nsec;
		attrs->ia_mtime.tv_sec = st.st_mtimespec.tv_sec;
		attrs->ia_mtime.tv_nsec = st.st_mtimespec.tv_nsec;
	}
	return 0;
}

int set_attr(const char *file, struct hostfs_iattr *attrs, int fd)
{
	/* also with FD: one opened to read must not change a read-only grant */
	ALLOW(file, 1, p);
	return do_set_attr(p, attrs, fd);
}

int make_symlink(const char *from, const char *to)
{
	REACH(from, 1, dfd, name);
	int r = symlinkat(to, dfd, name) ? NEG_ERRNO() : 0;
	close(dfd);
	return r;
}

int unlink_file(const char *file)
{
	ALLOW(file, 1, p);
	return unlinkat(AT_FDCWD, p, NO_LINKS) ? NEG_ERRNO() : 0;
}

int do_mkdir(const char *file, int mode)
{
	REACH(file, 1, dfd, name);
	int r = mkdirat(dfd, name, (mode_t)mode) ? NEG_ERRNO() : 0;
	close(dfd);
	return r;
}

int hostfs_do_rmdir(const char *file)
{
	ALLOW(file, 1, p);
	return unlinkat(AT_FDCWD, p, AT_REMOVEDIR | NO_LINKS) ? NEG_ERRNO() : 0;
}

int do_mknod(const char *file, int mode, unsigned int maj, unsigned int min)
{
	/* S_IF* type bits are the same on both */
	REACH(file, 1, dfd, name);
	int r = mknodat(dfd, name, (mode_t)mode, makedev(maj, min)) ? NEG_ERRNO() : 0;
	close(dfd);
	return r;
}

int link_file(const char *to, const char *from)
{
	/* TO as writable too: a second name in a writable grant would make a
	 * file of a read-only one writable */
	ALLOW(to, 1, t);
	ALLOW(from, 1, f);
	return linkat(AT_FDCWD, t, AT_FDCWD, f, NO_LINKS) ? NEG_ERRNO() : 0;
}

int hostfs_do_readlink(char *file, char *buf, int size)
{
	REACH(file, 0, dfd, name);
	ssize_t n = readlinkat(dfd, name, buf, (size_t)size);
	int e = n < 0 ? NEG_ERRNO() : 0;
	close(dfd);
	if (e)
		return e;
	if (n < size)
		buf[n] = '\0';
	return (int)n;
}

static int rename_flags(char *from, char *to, unsigned int dflags)
{
	ALLOW(from, 1, f);
	ALLOW(to, 1, t);
	return renameatx_np(AT_FDCWD, f, AT_FDCWD, t, dflags | RENAME_NOFOLLOW_ANY) ? NEG_ERRNO() : 0;
}

int rename_file(char *from, char *to)
{
	return rename_flags(from, to, 0);
}

int rename2_file(char *from, char *to, unsigned int flags)
{
	unsigned int dflags = 0;

	if (flags & ~(LINUX_RENAME_NOREPLACE | LINUX_RENAME_EXCHANGE))
		return -LINUX_EINVAL;
	if (flags & LINUX_RENAME_NOREPLACE)
		dflags |= RENAME_EXCL;
	if (flags & LINUX_RENAME_EXCHANGE)
		dflags |= RENAME_SWAP;
	return rename_flags(from, to, dflags);
}

int do_statfs(char *root, long *bsize_out, long long *blocks_out,
	      long long *bfree_out, long long *bavail_out,
	      long long *files_out, long long *ffree_out,
	      void *fsid_out, int fsid_size, long *namelen_out)
{
	struct statfs buf;
	long namelen;

	ALLOW(root, 0, p);
	int fd = open(p, O_RDONLY | O_NOFOLLOW_ANY | O_CLOEXEC);
	if (fd < 0 || fstatfs(fd, &buf) < 0) {
		int e = NEG_ERRNO();
		if (fd >= 0)
			close(fd);
		return e;
	}
	*bsize_out = buf.f_bsize;
	*blocks_out = (long long)buf.f_blocks;
	*bfree_out = (long long)buf.f_bfree;
	*bavail_out = (long long)buf.f_bavail;
	*files_out = (long long)buf.f_files;
	*ffree_out = (long long)buf.f_ffree;
	memcpy(fsid_out, &buf.f_fsid,
	       sizeof(buf.f_fsid) > (size_t)fsid_size ? (size_t)fsid_size : sizeof(buf.f_fsid));
	namelen = fpathconf(fd, _PC_NAME_MAX);
	*namelen_out = namelen > 0 ? namelen : 255;
	close(fd);
	return 0;
}

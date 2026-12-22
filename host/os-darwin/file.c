// SPDX-License-Identifier: GPL-2.0
/*
 * Files, sockets and terminals: the macOS port of arch/um/os-Linux/file.c
 * (Copyright (C) 2002 - 2007 Jeff Dike) plus the terminal downcalls that
 * replaced direct libc calls in the console drivers (decision 0004).
 *
 * Mostly POSIX. Differences from Linux, all deliberate:
 *  - errors are returned as negative *Linux* errno values (NEG_ERRNO);
 *  - no F_SETSIG: os_set_fd_async only makes the fd non-blocking, because
 *    I/O interrupts come from the kqueue thread in irq.c, not from SIGIO;
 *  - fallocate is F_PUNCHHOLE, with a write-zeroes fallback;
 *  - eventfd, SIOCGIFNAME and mremap do not exist; nothing M2 builds uses
 *    them, so they fail with ENOSYS.
 */
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/disk.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>

#include "internal.h"

#define CATCH_EINTR(expr) while ((errno = 0, ((expr) < 0)) && (errno == EINTR))

static void copy_stat(struct uml_stat *dst, const struct stat *src)
{
	*dst = (struct uml_stat) {
		.ust_dev     = src->st_dev,
		.ust_ino     = src->st_ino,
		.ust_mode    = src->st_mode,	/* S_IF* and permission bits match Linux */
		.ust_nlink   = src->st_nlink,
		.ust_uid     = src->st_uid,
		.ust_gid     = src->st_gid,
		.ust_size    = src->st_size,
		.ust_blksize = src->st_blksize,
		.ust_blocks  = src->st_blocks,
		.ust_atime   = src->st_atimespec.tv_sec,
		.ust_mtime   = src->st_mtimespec.tv_sec,
		.ust_ctime   = src->st_ctimespec.tv_sec,
	};
}

int os_stat_fd(const int fd, struct uml_stat *ubuf)
{
	struct stat sbuf;
	int err;

	CATCH_EINTR(err = fstat(fd, &sbuf));
	if (err < 0)
		return NEG_ERRNO();
	if (ubuf)
		copy_stat(ubuf, &sbuf);
	return 0;
}

int os_stat_file(const char *file_name, struct uml_stat *ubuf)
{
	struct stat sbuf;
	int err;

	CATCH_EINTR(err = stat(file_name, &sbuf));
	if (err < 0)
		return NEG_ERRNO();
	if (ubuf)
		copy_stat(ubuf, &sbuf);
	return 0;
}

int os_access(const char *file, int mode)
{
	int amode = (mode & OS_ACC_R_OK ? R_OK : 0) |
		    (mode & OS_ACC_W_OK ? W_OK : 0) |
		    (mode & OS_ACC_X_OK ? X_OK : 0);

	return access(file, amode ? amode : F_OK) < 0 ? NEG_ERRNO() : 0;
}

/* Linux's only user is hostaudio, which passes Linux ioctl numbers through
 * verbatim; they mean nothing to Darwin. Not built for linoxs. */
int os_ioctl_generic(int fd, unsigned int cmd, unsigned long arg)
{
	(void)fd; (void)cmd; (void)arg;
	return -LINUX_ENOSYS;
}

/* SIOCGIFNAME on a tap fd: there are no tap devices on macOS. */
int os_get_ifname(int fd, char *namebuf)
{
	(void)fd; (void)namebuf;
	return -LINUX_ENOSYS;
}

int os_mode_fd(int fd, int mode)
{
	int err;

	CATCH_EINTR(err = fchmod(fd, mode));
	return err < 0 ? NEG_ERRNO() : 0;
}

int os_file_type(char *file)
{
	struct uml_stat buf;
	int err = os_stat_file(file, &buf);

	if (err < 0)
		return err;
	if (S_ISDIR(buf.ust_mode))
		return OS_TYPE_DIR;
	if (S_ISLNK(buf.ust_mode))
		return OS_TYPE_SYMLINK;
	if (S_ISCHR(buf.ust_mode))
		return OS_TYPE_CHARDEV;
	if (S_ISBLK(buf.ust_mode))
		return OS_TYPE_BLOCKDEV;
	if (S_ISFIFO(buf.ust_mode))
		return OS_TYPE_FIFO;
	if (S_ISSOCK(buf.ust_mode))
		return OS_TYPE_SOCK;
	return OS_TYPE_FILE;
}

int os_file_mode(const char *file, struct openflags *mode_out)
{
	int err;

	*mode_out = (struct openflags) { 0 };

	err = access(file, W_OK);
	if (err && errno != EACCES)
		return NEG_ERRNO();
	if (!err)
		mode_out->w = 1;

	err = access(file, R_OK);
	if (err && errno != EACCES)
		return NEG_ERRNO();
	if (!err)
		mode_out->r = 1;

	return err ? NEG_ERRNO() : 0;
}

int os_open_file(const char *file, struct openflags flags, int mode)
{
	int fd, err, f;

	if (flags.r && flags.w)
		f = O_RDWR;
	else if (flags.w)
		f = O_WRONLY;
	else
		f = O_RDONLY;
	if (flags.s)
		f |= O_SYNC;
	if (flags.c)
		f |= O_CREAT;
	if (flags.t)
		f |= O_TRUNC;
	if (flags.e)
		f |= O_EXCL;
	if (flags.a)
		f |= O_APPEND;
	if (flags.cl)
		f |= O_CLOEXEC;

	fd = open(file, f, mode);
	if (fd < 0)
		return NEG_ERRNO();
	(void)err;
	return fd;
}

int os_connect_socket(const char *name)
{
	struct sockaddr_un sock = { .sun_family = AF_UNIX };
	int fd, err;

	if (!strcmp(name, "linoxs-gpu"))
		return linoxs_gpu_start();
	snprintf(sock.sun_path, sizeof(sock.sun_path), "%s", name);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return NEG_ERRNO();
	if (connect(fd, (struct sockaddr *)&sock, sizeof(sock))) {
		err = NEG_ERRNO();
		close(fd);
		return err;
	}
	return fd;
}

int os_dup_file(int fd)
{
	int new_fd = dup(fd);

	return new_fd < 0 ? NEG_ERRNO() : new_fd;
}

void os_close_file(int fd)
{
	close(fd);
}

int os_seek_file(int fd, unsigned long long offset)
{
	off_t actual = lseek(fd, (off_t)offset, SEEK_SET);

	return actual != (off_t)offset ? NEG_ERRNO() : 0;
}

int os_read_file(int fd, void *buf, int len)
{
	ssize_t n = read(fd, buf, len);

	return n < 0 ? NEG_ERRNO() : (int)n;
}

int os_pread_file(int fd, void *buf, int len, unsigned long long offset)
{
	ssize_t n = pread(fd, buf, len, (off_t)offset);

	return n < 0 ? NEG_ERRNO() : (int)n;
}

int os_write_file(int fd, const void *buf, int len)
{
	ssize_t n = write(fd, buf, len);

	return n < 0 ? NEG_ERRNO() : (int)n;
}

int os_pwrite_file(int fd, const void *buf, int len, unsigned long long offset)
{
	ssize_t n = pwrite(fd, buf, len, (off_t)offset);

	return n < 0 ? NEG_ERRNO() : (int)n;
}

/* Linux uses fdatasync. Darwin's fsync is the same promise (data handed to
 * the drive, not flushed from its cache: that would be F_FULLFSYNC). */
int os_sync_file(int fd)
{
	return fsync(fd) < 0 ? NEG_ERRNO() : 0;
}

int os_file_size(const char *file, unsigned long long *size_out)
{
	struct uml_stat buf;
	int err = os_stat_file(file, &buf);

	if (err < 0)
		return err;

	if (S_ISBLK(buf.ust_mode) || S_ISCHR(buf.ust_mode)) {
		uint64_t count = 0;
		uint32_t bsize = 0;
		int fd = open(file, O_RDONLY);

		if (fd < 0)
			return NEG_ERRNO();
		if (ioctl(fd, DKIOCGETBLOCKCOUNT, &count) < 0 ||
		    ioctl(fd, DKIOCGETBLOCKSIZE, &bsize) < 0) {
			err = NEG_ERRNO();
			close(fd);
			return err;
		}
		close(fd);
		*size_out = count * bsize;
		return 0;
	}
	*size_out = buf.ust_size;
	return 0;
}

int os_file_modtime(const char *file, long long *modtime)
{
	struct uml_stat buf;
	int err = os_stat_file(file, &buf);

	if (err < 0)
		return err;
	*modtime = buf.ust_mtime;
	return 0;
}

int os_set_exec_close(int fd)
{
	int err;

	CATCH_EINTR(err = fcntl(fd, F_SETFD, FD_CLOEXEC));
	return err < 0 ? NEG_ERRNO() : 0;
}

int os_pipe(int *fds, int stream, int close_on_exec)
{
	int err;

	if (socketpair(AF_UNIX, stream ? SOCK_STREAM : SOCK_DGRAM, 0, fds) < 0)
		return NEG_ERRNO();
	/* Darwin raises SIGPIPE per socket unless told not to. */
	for (int i = 0; i < 2; i++) {
		int one = 1;
		setsockopt(fds[i], SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
	}
	if (!close_on_exec)
		return 0;
	err = os_set_exec_close(fds[0]);
	if (!err)
		err = os_set_exec_close(fds[1]);
	if (err) {
		close(fds[0]);
		close(fds[1]);
	}
	return err;
}

static int set_fl(int fd, int set, int clear)
{
	int flags = fcntl(fd, F_GETFL);

	if (flags < 0)
		return NEG_ERRNO();
	flags = (flags | set) & ~clear;
	return fcntl(fd, F_SETFL, flags) < 0 ? NEG_ERRNO() : 0;
}

/* No O_ASYNC/F_SETSIG: readiness reaches the kernel through the kqueue in
 * irq.c, so "async" here only means non-blocking. */
int os_set_fd_async(int fd)
{
	int err = set_fl(fd, O_NONBLOCK, 0);

	/* A kqueue (os_evset_new) has no such flag, and never blocks. */
	return err == -linoxs_errno(ENOTTY) ? 0 : err;
}

int os_clear_fd_async(int fd)
{
	return set_fl(fd, 0, O_NONBLOCK);
}

int os_set_fd_block(int fd, int blocking)
{
	return blocking ? set_fl(fd, 0, O_NONBLOCK) : set_fl(fd, O_NONBLOCK, 0);
}

int os_accept_connection(int fd)
{
	int new = accept(fd, NULL, 0);

	return new < 0 ? NEG_ERRNO() : new;
}

int os_shutdown_socket(int fd, int r, int w)
{
	int what;

	if (r && w)
		what = SHUT_RDWR;
	else if (r)
		what = SHUT_RD;
	else if (w)
		what = SHUT_WR;
	else
		return -LINUX_EINVAL;
	return shutdown(fd, what) < 0 ? NEG_ERRNO() : 0;
}

long os_rcv_fd_msg(int fd, int *fds, unsigned int n_fds, void *data,
		   unsigned long data_len)
{
#define MAX_RCV_FDS 2
	char buf[CMSG_SPACE(sizeof(int) * MAX_RCV_FDS)];
	struct iovec iov = { .iov_base = data, .iov_len = data_len };
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = buf,
		.msg_controllen = CMSG_SPACE(sizeof(int) * n_fds),
	};
	struct cmsghdr *cmsg;
	ssize_t n;

	if (n_fds > MAX_RCV_FDS)
		return -LINUX_EINVAL;
	n = recvmsg(fd, &msg, 0);
	if (n < 0)
		return NEG_ERRNO();
	cmsg = CMSG_FIRSTHDR(&msg);
	if (!cmsg || cmsg->cmsg_level != SOL_SOCKET ||
	    cmsg->cmsg_type != SCM_RIGHTS)
		return n;
	memcpy(fds, CMSG_DATA(cmsg), cmsg->cmsg_len - CMSG_LEN(0));
	return n;
}

int os_create_unix_socket(const char *file, int len, int close_on_exec)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	int sock, err;

	sock = socket(PF_UNIX, SOCK_DGRAM, 0);
	if (sock < 0)
		return NEG_ERRNO();
	if (close_on_exec)
		os_set_exec_close(sock);
	if (len > (int)sizeof(addr.sun_path))
		len = sizeof(addr.sun_path);
	snprintf(addr.sun_path, len, "%s", file);
	if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		err = NEG_ERRNO();
		close(sock);
		return err;
	}
	return sock;
}

/* The kernel writes to fds 1 and 2 directly; nothing is buffered. */
void os_flush_stdout(void)
{
}

int os_lock_file(int fd, int excl)
{
	struct flock lock = {
		.l_type = excl ? F_WRLCK : F_RDLCK,
		.l_whence = SEEK_SET,
	};
	int save;

	if (!fcntl(fd, F_SETLK, &lock))
		return 0;
	save = NEG_ERRNO();
	if (fcntl(fd, F_GETLK, &lock))
		return NEG_ERRNO();
	fprintf(stderr, "linoxs: F_SETLK failed, file already locked by pid %d\n",
		lock.l_pid);
	return save;
}

/* Darwin dev_t: 8-bit major, 24-bit minor. The kernel only uses these to
 * describe host files back to itself, so the host's own encoding is right. */
unsigned os_major(unsigned long long dev)
{
	return major((dev_t)dev);
}

unsigned os_minor(unsigned long long dev)
{
	return minor((dev_t)dev);
}

unsigned long long os_makedev(unsigned maj, unsigned min)
{
	return makedev(maj, min);
}

static int write_zeroes(int fd, unsigned long long offset, int len)
{
	static const char zero[16384];

	while (len > 0) {
		int chunk = len < (int)sizeof(zero) ? len : (int)sizeof(zero);
		ssize_t n = pwrite(fd, zero, chunk, (off_t)offset);

		if (n < 0)
			return NEG_ERRNO();
		offset += n;
		len -= n;
	}
	return 0;
}

/* FALLOC_FL_PUNCH_HOLE|KEEP_SIZE. F_PUNCHHOLE wants the range aligned to
 * the file system's block size (4 KiB on APFS); the rest at either end is
 * written with zeroes, which reads back the same, and so is all of it where
 * there are no holes. */
int os_falloc_punch(int fd, unsigned long long offset, int len)
{
	const unsigned long long block = 4096, end = offset + (unsigned int)len;
	unsigned long long from = (offset + block - 1) & ~(block - 1), to = end & ~(block - 1);
	fpunchhole_t ph = { .fp_offset = (off_t)from, .fp_length = (off_t)(to - from) };
	int err;

	if (from >= to)
		return write_zeroes(fd, offset, len);
	if (fcntl(fd, F_PUNCHHOLE, &ph)) {
		if (errno != EINVAL && errno != ENOTSUP)
			return NEG_ERRNO();
		return write_zeroes(fd, offset, len);
	}
	err = write_zeroes(fd, offset, (int)(from - offset));
	return err ? err : write_zeroes(fd, to, (int)(end - to));
}

/* FALLOC_FL_ZERO_RANGE|KEEP_SIZE: a hole reads as zeroes too. */
int os_falloc_zeroes(int fd, unsigned long long offset, int len)
{
	return os_falloc_punch(fd, offset, len);
}

/* vhost-user only, which does without: kicks go over its socket. */
int os_eventfd(unsigned int initval, int flags)
{
	(void)initval; (void)flags;
	return -LINUX_ENOSYS;
}

int os_sendmsg_fds(int fd, const void *buf, unsigned int len, const int *fds,
		   unsigned int fds_num)
{
	struct iovec iov = { .iov_base = (void *)buf, .iov_len = len };
	union {
		char control[CMSG_SPACE(sizeof(int) * OS_SENDMSG_MAX_FDS)];
		struct cmsghdr align;
	} u;
	unsigned int fds_size = sizeof(int) * fds_num;
	struct msghdr msg = {
		.msg_iov = &iov,
		.msg_iovlen = 1,
		.msg_control = u.control,
		.msg_controllen = CMSG_SPACE(fds_size),
	};
	struct cmsghdr *cmsg;
	ssize_t err;

	if (fds_num > OS_SENDMSG_MAX_FDS)
		return -LINUX_EINVAL;
	if (!fds_num)
		return os_write_file(fd, buf, (int)len);
	memset(u.control, 0, sizeof(u.control));
	cmsg = CMSG_FIRSTHDR(&msg);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(fds_size);
	memcpy(CMSG_DATA(cmsg), fds, fds_size);
	err = sendmsg(fd, &msg, 0);
	return err < 0 ? NEG_ERRNO() : (int)err;
}

int os_poll(unsigned int n, const int *fds)
{
	struct pollfd pollfds[2] = { 0 };
	unsigned int i;

	if (n > 2)
		return -LINUX_EINVAL;
	for (i = 0; i < n; i++) {
		pollfds[i].fd = fds[i];
		pollfds[i].events = POLLIN;
	}
	if (poll(pollfds, n, -1) < 0)
		return NEG_ERRNO();
	for (i = 0; i < n; i++)
		if (pollfds[i].revents)
			return i;
	return -LINUX_EIO;
}

int os_poll_fd(int fd, int for_write, int timeout_ms)
{
	struct pollfd p = { .fd = fd, .events = for_write ? POLLOUT : POLLIN };
	int n = poll(&p, 1, timeout_ms);

	return n < 0 ? NEG_ERRNO() : n;
}

void *os_mmap_rw_shared(int fd, unsigned long size)
{
	void *res = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);

	return res == MAP_FAILED ? NULL : res;
}

/* No mremap on Darwin. Only the vector and vfio drivers grow shared
 * mappings, and neither is built for linoxs. */
void *os_mremap_rw_shared(void *old_addr, unsigned long old_size,
			  unsigned long new_size)
{
	(void)old_addr; (void)old_size; (void)new_size;
	return NULL;
}

/* ---- terminals ---- */

int os_isatty(int fd)
{
	return isatty(fd) ? 1 : 0;
}

int os_window_size(int fd, int *rows_out, int *cols_out)
{
	struct winsize size;

	if (ioctl(fd, TIOCGWINSZ, &size) < 0)
		return NEG_ERRNO();
	*rows_out = size.ws_row;
	*cols_out = size.ws_col;
	return 0;
}

_Static_assert(sizeof(struct termios) <= OS_TTY_STATE_SIZE,
	       "OS_TTY_STATE_SIZE too small for Darwin's struct termios");

int os_tty_save(int fd, void *buf, int len)
{
	struct termios t;

	if (len < (int)sizeof(t))
		return -LINUX_EINVAL;
	if (tcgetattr(fd, &t) < 0)
		return NEG_ERRNO();
	memcpy(buf, &t, sizeof(t));
	return 0;
}

int os_tty_restore(int fd, const void *buf, int len)
{
	struct termios t;
	int err;

	if (len < (int)sizeof(t))
		return -LINUX_EINVAL;
	memcpy(&t, buf, sizeof(t));
	CATCH_EINTR(err = tcsetattr(fd, TCSAFLUSH, &t));
	return err < 0 ? NEG_ERRNO() : 0;
}

int raw(int fd)
{
	struct termios tt;
	int err;

	CATCH_EINTR(err = tcgetattr(fd, &tt));
	if (err < 0)
		return NEG_ERRNO();
	cfmakeraw(&tt);
	CATCH_EINTR(err = tcsetattr(fd, TCSADRAIN, &tt));
	return err < 0 ? NEG_ERRNO() : 0;
}

static int write_all(int fd, const char *buf, int n)
{
	int done = 0;

	while (done < n) {
		ssize_t w = write(fd, buf + done, n - done);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN) {
				struct pollfd p = { .fd = fd, .events = POLLOUT };
				poll(&p, 1, -1);
				continue;
			}
			return done ? done : NEG_ERRNO();
		}
		done += w;
	}
	return done;
}

/* chan_user.c's generic_console_write: on a terminal in raw mode, turn
 * output processing on for the write so "\n" also returns the carriage. */
int os_console_write(int fd, const char *buf, int n)
{
	struct termios save, new;
	int err, tty = isatty(fd);

	if (tty && tcgetattr(fd, &save) == 0) {
		new = save;
		new.c_oflag |= OPOST;
		CATCH_EINTR(err = tcsetattr(fd, TCSAFLUSH, &new));
		err = write_all(fd, buf, n);
		tcsetattr(fd, TCSAFLUSH, &save);
		return err;
	}
	return write_all(fd, buf, n);
}

/* A pty master for the "pty" console channel (not built for M2). */
int get_pty(void)
{
	int fd = posix_openpt(O_RDWR | O_NOCTTY);

	if (fd < 0)
		return NEG_ERRNO();
	if (grantpt(fd) < 0 || unlockpt(fd) < 0) {
		int err = NEG_ERRNO();
		close(fd);
		return err;
	}
	return fd;
}

int os_fd_poll(int fd, int events)
{
	struct pollfd p = { .fd = fd, .events = (short)events };
	int n;

	/* An interrupt can end it with EINTR even though it does not wait.
	 * The kernel would take an error for "ready" (EPOLLERR). */
	CATCH_EINTR(n = poll(&p, 1, 0));
	if (n < 0)
		return NEG_ERRNO();
	return n ? p.revents : 0;
}

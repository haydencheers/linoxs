// SPDX-License-Identifier: GPL-2.0
/*
 * Physical memory and host mappings: the macOS port of the memory parts of
 * arch/um/os-Linux/{mem.c,process.c,util.c} (Copyright (C) 2002 - 2007
 * Jeff Dike).
 *
 * UML's "physical memory" is a host file mapped MAP_SHARED, so the same
 * page can appear at its physmem address and again in vmalloc. Linux uses
 * an unlinked file on tmpfs; macOS has no tmpfs and no O_TMPFILE, so this is
 * a POSIX shared-memory object, unlinked as soon as it is open. Its pages
 * are anonymous VM, never written to disk except by swap.
 *
 * Every address the kernel maps lies inside the range the loader reserved
 * (loader.c). Unmapping must not hand a hole back to the host's allocator,
 * so os_unmap_memory replaces the range with a PROT_NONE reservation
 * instead of calling munmap.
 */
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include "internal.h"

/* LINOXS_MEM_TO=FD: a socket of whoever started us, who gets a descriptor of
 * the machine's memory too: `linoxs gui` draws windows from it. */
static void pass_on(int fd)
{
	const char *e = getenv("LINOXS_MEM_TO");
	union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c = { 0 };
	char one = 'M';
	struct iovec v = { &one, 1 };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };

	if (!e || !*e)
		return;
	c.h.cmsg_len = CMSG_LEN(sizeof(int));
	c.h.cmsg_level = SOL_SOCKET;
	c.h.cmsg_type = SCM_RIGHTS;
	memcpy(CMSG_DATA(&c.h), &fd, sizeof(fd));
	sendmsg(atoi(e), &m, 0);
	close(atoi(e));
}

int create_mem_file(unsigned long long len)
{
	static unsigned int seq;
	char name[64];
	int fd, err;

	for (int tries = 0; tries < 16; tries++) {
		snprintf(name, sizeof(name), "/linoxs.%d.%u", getpid(), seq++);
		fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (fd >= 0)
			break;
		if (errno != EEXIST)
			return NEG_ERRNO();
	}
	if (fd < 0)
		return NEG_ERRNO();
	shm_unlink(name);

	if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || ftruncate(fd, (off_t)len) < 0) {
		err = NEG_ERRNO();
		close(fd);
		return err;
	}
	pass_on(fd);
	return fd;
}

static int prot_of(int r, int w, int x)
{
	return (r ? PROT_READ : 0) | (w ? PROT_WRITE : 0) | (x ? PROT_EXEC : 0);
}

int os_map_memory(void *virt, int fd, unsigned long long off, unsigned long len,
		  int r, int w, int x)
{
	void *loc = mmap(virt, len, prot_of(r, w, x), MAP_SHARED | MAP_FIXED,
			 fd, (off_t)off);

	if (loc == MAP_FAILED) {
		int err = NEG_ERRNO();
		/* LINOXS_TRACE_MAP=1: say which mapping the host refused (a
		 * kernel that panics this early has no console yet) */
		if (getenv("LINOXS_TRACE_MAP"))
			fprintf(stderr, "linoxs: os_map_memory(%p, fd %d, off 0x%llx, "
				"len 0x%lx, %c%c%c): %s\n", virt, fd, off, len,
				r ? 'r' : '-', w ? 'w' : '-', x ? 'x' : '-',
				strerror(errno));
		return err;
	}
	return 0;
}

int os_protect_memory(void *addr, unsigned long len, int r, int w, int x)
{
	int ret = mprotect(addr, len, prot_of(r, w, x)) < 0 ? NEG_ERRNO() : 0;

	if (getenv("LINOXS_TRACE_MAP"))	/* see os_map_memory */
		fprintf(stderr, "linoxs: os_protect_memory(%p, len 0x%lx, %c%c%c): %d\n",
			addr, len, r ? 'r' : '-', w ? 'w' : '-', x ? 'x' : '-', ret);
	return ret;
}

int os_unmap_memory(void *addr, int len)
{
	void *loc = mmap(addr, len, PROT_NONE,
			 MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0);

	return loc == MAP_FAILED ? NEG_ERRNO() : 0;
}

/* MADV_REMOVE (free the backing pages of a shared mapping) has no Darwin
 * equivalent for shared memory. Report "cannot drop"; UML then never calls
 * os_drop_memory. */
int can_drop_memory(void)
{
	return 0;
}

int os_drop_memory(void *addr, int length)
{
	(void)addr; (void)length;
	return -LINUX_ENOSYS;
}

/*
 * Free guest memory. Darwin has no call that frees pages of shared memory,
 * but these work on it, through one of its mappings for all of them, the
 * VM's included (measured: plan B.1, results/memory/). The pages may stay
 * until macOS wants some; they count as free.
 */
int os_memory_give(void *addr, unsigned long len)
{
	return madvise(addr, len, MADV_FREE_REUSABLE) < 0 ? NEG_ERRNO() : 0;
}

void os_memory_take(void *addr, unsigned long len)
{
	/* It fails for memory that was not given, which is no harm. */
	madvise(addr, len, MADV_FREE_REUSE);
}

static int pressure_pipe[2] = { -1, -1 };

static void pressure_event(void *unused)
{
	(void)unused;
	(void)!write(pressure_pipe[1], "p", 1);
}

int os_memory_pressure_fd(void)
{
	dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
	dispatch_source_t src[2];

	if (pressure_pipe[0] >= 0)
		return pressure_pipe[0];
	if (pipe(pressure_pipe))
		return NEG_ERRNO();
	for (int i = 0; i < 2; i++) {
		fcntl(pressure_pipe[i], F_SETFD, FD_CLOEXEC);
		fcntl(pressure_pipe[i], F_SETFL, O_NONBLOCK);
	}
	/* The source watches the signal, which must do nothing by itself. */
	signal(SIGUSR1, SIG_IGN);
	src[0] = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
		DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, q);
	src[1] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGUSR1, 0, q);
	for (int i = 0; i < 2; i++) {
		if (!src[i])
			continue;
		dispatch_source_set_event_handler_f(src[i], pressure_event);
		dispatch_resume(src[i]);
	}
	return pressure_pipe[0];
}

void stack_protections(unsigned long address)
{
	/* UM_THREAD_SIZE: 4 pages of 16K (THREAD_SIZE_ORDER 2, PAGE_SHIFT 14). */
	if (mprotect((void *)address, 4 * 16384, PROT_READ | PROT_WRITE) < 0) {
		char msg[96];
		snprintf(msg, sizeof(msg), "protecting stack failed, errno = %d",
			 errno);
		linoxs_up->panic_str(msg);
	}
}

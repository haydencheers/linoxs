// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs: run the User-mode Linux kernel as a macOS process.
 *
 *   linoxs [--kernel PATH] [--reserve SIZE] [kernel arguments ...]
 *
 * The kernel image defaults to $LINOXS_KERNEL, then
 * build/uml-linoxs/linux.elf. Kernel arguments are UML's (mem=, ubd0=, ...).
 *
 * The host side of UML's arch/um/os-Linux/main.c (Copyright (C) 2000 - 2007
 * Jeff Dike): load the image, swap tables with it, call linux_main on this
 * thread -- which becomes the kernel's one CPU -- and tidy up afterwards.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>

#include "os-darwin/internal.h"

extern char **environ;

static unsigned long parse_size(const char *s)
{
	char *end;
	unsigned long v = strtoul(s, &end, 0);

	switch (*end) {
	case 'G': case 'g': v <<= 30; break;
	case 'M': case 'm': v <<= 20; break;
	case 'K': case 'k': v <<= 10; break;
	}
	return v;
}

/* The kernel's console and hostfd devices make stdio non-blocking, and the
 * file descriptions are shared with whoever started us (a shell's
 * terminal): put the flags back on the way out. */
static int stdio_flags[3] = { -1, -1, -1 };

static void restore_stdio(void)
{
	for (int fd = 0; fd < 3; fd++)
		if (stdio_flags[fd] >= 0)
			fcntl(fd, F_SETFL, stdio_flags[fd]);
}

static void last_ditch_exit(int sig)
{
	if (linoxs_up)
		linoxs_up->uml_cleanup();
	restore_stdio();
	_exit(128 + sig);
}

static void install_fatal_handler(int sig)
{
	struct sigaction action = { 0 };

	sigemptyset(&action.sa_mask);
	action.sa_flags = SA_RESETHAND | SA_NODEFER;
	action.sa_handler = last_ditch_exit;
	sigaction(sig, &action, NULL);
}

/*
 * UML bounds vmalloc by the address of argv ("the stack"). Give the kernel
 * a copy of argv in the top of the reserved range, so that bound is the
 * range's own end rather than wherever this process's stack happens to be.
 */
static char **argv_in_range(int argc, char **argv)
{
	const unsigned long size = 1UL << 20;
	unsigned long at = linoxs_image.top - 2 * size;
	char **out, *strs;
	size_t need = (argc + 1) * sizeof(char *);

	for (int i = 0; i < argc; i++)
		need += strlen(argv[i]) + 1;
	if (need > size)
		return NULL;
	if (mmap((void *)at, size, PROT_READ | PROT_WRITE,
		 MAP_ANON | MAP_PRIVATE | MAP_FIXED, -1, 0) == MAP_FAILED)
		return NULL;
	out = (char **)at;
	strs = (char *)(out + argc + 1);
	for (int i = 0; i < argc; i++) {
		out[i] = strs;
		strs = stpcpy(strs, argv[i]) + 1;
	}
	out[argc] = NULL;
	return out;
}

/*
 * hostfs keeps a host fd open for every guest file it has open or cached,
 * so a guest that touches many files (dpkg reading its .list files) runs
 * past Terminal's default soft limit of 256. Raise the soft limit to the
 * most the system allows this process.
 */
static void raise_fd_limit(void)
{
	struct rlimit rl;
	int max = 0;
	size_t len = sizeof(max);

	if (getrlimit(RLIMIT_NOFILE, &rl))
		return;
	rlim_t want = rl.rlim_max;
	if (!sysctlbyname("kern.maxfilesperproc", &max, &len, NULL, 0) &&
	    max > 0 && (rlim_t)max < want)
		want = (rlim_t)max;
	if (want > rl.rlim_cur) {
		rl.rlim_cur = want;
		setrlimit(RLIMIT_NOFILE, &rl);
	}
}

int main(int argc, char **argv)
{
	const char *kernel = getenv("LINOXS_KERNEL");
	unsigned long reserve = 64UL << 30;
	char err[256], **kargv;
	int kargc = 0, ret;
	linoxs_kernel_entry_fn entry;
	sigset_t pipe;

	if (!kernel)
		kernel = "build/uml-linoxs/linux.elf";
	raise_fd_limit();

	kargv = calloc(argc + 1, sizeof(char *));
	kargv[kargc++] = "linux";
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--kernel") && i + 1 < argc)
			kernel = argv[++i];
		else if (!strcmp(argv[i], "--reserve") && i + 1 < argc)
			reserve = parse_size(argv[++i]);
		else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			fprintf(stderr, "usage: %s [--kernel PATH] [--reserve SIZE] "
				"[kernel arguments ...]\n", argv[0]);
			return 2;
		} else
			kargv[kargc++] = argv[i];
	}

	/* This thread runs the kernel. Touch the thread-local interrupt
	 * state now, outside any signal handler (Darwin allocates TLVs on
	 * first use). */
	linoxs_cpu_thread = pthread_self();
	(void)um_get_signals();

	sigemptyset(&pipe);
	sigaddset(&pipe, SIGPIPE);
	pthread_sigmask(SIG_BLOCK, &pipe, NULL);

	ret = linoxs_irq_init();
	if (ret) {
		fprintf(stderr, "linoxs: starting the irq thread: %d\n", ret);
		return 1;
	}

	if (linoxs_load_kernel(kernel, reserve, &linoxs_image, err, sizeof(err))) {
		fprintf(stderr, "linoxs: %s\n", err);
		return 1;
	}
	linoxs_klog_init(kernel, linoxs_image.base);

	entry = (linoxs_kernel_entry_fn)linoxs_image.entry;
	if (entry(&linoxs_downcalls, &linoxs_up) || !linoxs_up ||
	    linoxs_up->version != LINOXS_HOSTABI_VERSION) {
		fprintf(stderr, "linoxs: %s: host ABI version mismatch\n", kernel);
		return 1;
	}

	char **in_range = argv_in_range(kargc, kargv);
	if (!in_range) {
		fprintf(stderr, "linoxs: cannot place the kernel's argv\n");
		return 1;
	}

	for (int fd = 0; fd < 3; fd++)
		stdio_flags[fd] = fcntl(fd, F_GETFL);
	for (int i = 1; i < kargc; i++)
		if (!strcmp(kargv[i], "quiet"))
			linoxs_quiet = 1;
	install_fatal_handler(SIGINT);
	install_fatal_handler(SIGTERM);
	linoxs_host_signals_init(last_ditch_exit);

	ret = linoxs_up->linux_main(kargc, in_range, environ);

	/* As os-Linux/main.c: stop the timer, quiesce I/O, let pending
	 * interrupts run before leaving. */
	os_timer_disable(0);
	ret = linoxs_up->deactivate_all_fds();
	if (ret)
		fprintf(stderr, "linoxs: deactivate_all_fds failed, err = %d\n",
			-ret);
	unblock_signals();
	os_info_str("\n");
	restore_stdio();
	/* A reboot request (linux_main returning nonzero) ends the process
	 * too: rerun linoxs to boot again. */
	return *linoxs_up->uml_exitcode;
}

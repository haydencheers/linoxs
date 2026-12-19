// SPDX-License-Identifier: GPL-2.0
/*
 * Processes, helpers, threads, umid and host information: the macOS port of
 * arch/um/os-Linux/{process.c,helper.c,umid.c,util.c,start_up.c}
 * (Copyright (C) 2002 - 2008 Jeff Dike).
 *
 * What changed for macOS:
 *  - no ptrace stubs and no seccomp: those probes and the ptrace kill paths
 *    are gone (the HVF backend replaces them in M3);
 *  - futex is os_sync_wait_on_address (macOS 14.4+);
 *  - helpers are fork+exec; helper threads are pthreads; UML's clone()d
 *    helper "threads" sharing the address space (run_helper_thread) have no
 *    callers in this build and fail with ENOSYS;
 *  - the umid directory lives under $TMPDIR, not ~/.uml.
 */
#include <fcntl.h>
#include <os/os_sync_wait_on_address.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/random.h>
#include <sys/sysctl.h>
#include <sys/utsname.h>
#include <sys/wait.h>

#include "internal.h"

/* ---- processes ---- */

int os_reap_child(void)
{
	int status;

	return waitpid(-1, &status, WNOHANG);
}

/*
 * UML calls these two with mm_id->pid, which was the pid of an mm's stub
 * process. Under linoxs it is the mm's VM address-space id (vm.c), and
 * nothing else calls them, so: "alarm the process" = make the running vCPU
 * return to the kernel, "kill the ptraced stub" = destroy the address space.
 */
void os_alarm_process(int pid)
{
	(void)pid;
	linoxs_vm_kick();
}

void os_kill_process(int pid, int reap_child)
{
	if (pid <= 0)
		return;
	block_signals();
	kill(pid, SIGKILL);
	if (reap_child)
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
	unblock_signals();
}

void os_kill_ptraced_process(int pid, int reap_child)
{
	(void)reap_child;
	linoxs_vm_as_destroy(pid);
}

int os_getpid(void)
{
	return getpid();
}

/* PR_SET_PDEATHSIG only matters for stub processes, which linoxs has none of. */
void os_set_pdeathsig(void)
{
}

int os_futex_wait(void *uaddr, unsigned int val)
{
	int r;

	/* EFAULT: macOS had the page swapped out, and wants to be asked again
	 * (os_sync_wait_on_address.h). */
	do {
		r = os_sync_wait_on_address(uaddr, val, sizeof(unsigned int),
					    OS_SYNC_WAIT_ON_ADDRESS_NONE);
	} while (r < 0 && (errno == EINTR || errno == EFAULT));
	return r < 0 ? NEG_ERRNO() : 0;
}

int os_futex_wake(void *uaddr)
{
	int r = os_sync_wake_by_address_all(uaddr, sizeof(unsigned int),
					    OS_SYNC_WAKE_BY_ADDRESS_NONE);

	/* ENOENT: nobody was waiting, which futex reports as 0 woken. */
	if (r < 0 && errno != ENOENT)
		return NEG_ERRNO();
	return 0;
}

/* ---- helpers ---- */

/* execvp without allocating; buf is scratch of at least PATH_MAX. */
int execvp_noalloc(char *buf, const char *file, char *const argv[])
{
	(void)buf;
	execvp(file, argv);
	return NEG_ERRNO();
}

int run_helper(void (*pre_exec)(void *), void *pre_data, char **argv)
{
	int fds[2], pid, n, err;

	if (pipe(fds) < 0)
		return NEG_ERRNO();
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);

	pid = fork();
	if (pid < 0) {
		err = NEG_ERRNO();
		close(fds[0]);
		close(fds[1]);
		return err;
	}
	if (pid == 0) {
		sigset_t none;

		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		close(fds[0]);
		if (pre_exec)
			pre_exec(pre_data);
		execvp(argv[0], argv);
		err = linoxs_errno(errno);
		write(fds[1], &err, sizeof(err));
		_exit(127);
	}
	close(fds[1]);
	do {
		n = read(fds[0], &err, sizeof(err));
	} while (n < 0 && errno == EINTR);
	close(fds[0]);
	if (n == sizeof(err)) {
		waitpid(pid, NULL, 0);
		return -err;
	}
	return pid;
}

int run_helper_thread(int (*proc)(void *), void *arg, unsigned int flags,
		      unsigned long *stack_out)
{
	(void)proc; (void)arg; (void)flags; (void)stack_out;
	return -LINUX_ENOSYS;
}

int helper_wait(int pid)
{
	int status, ret;

	do {
		ret = waitpid(pid, &status, 0);
	} while (ret < 0 && errno == EINTR);
	if (ret < 0)
		return NEG_ERRNO();
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return -LINUX_EIO;
	return 0;
}

struct os_helper_thread {
	pthread_t handle;
	void *(*routine)(void *);
	void *arg;
};

static void *helper_thread(void *arg)
{
	struct os_helper_thread *td = arg;

	linoxs_helper_thread_init();
	return td->routine(td->arg);
}

int os_run_helper_thread(struct os_helper_thread **td_out,
			 void *(*routine)(void *), void *arg)
{
	struct os_helper_thread *td;
	sigset_t all, old;
	int err;

	/* Host memory: the handle never reaches the kernel's allocator
	 * (UML used uml_kmalloc, whose GFP flags would have to cross the
	 * boundary as kernel-internal values). */
	td = malloc(sizeof(*td));
	if (!td)
		return -LINUX_ENOMEM;

	/* The thread starts with every signal blocked, so no IRQ signal is
	 * ever delivered to it; routine may then narrow the mask itself. */
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	td->routine = routine;
	td->arg = arg;
	err = pthread_create(&td->handle, NULL, helper_thread, td);
	pthread_sigmask(SIG_SETMASK, &old, NULL);

	if (err) {
		free(td);
		return -linoxs_errno(err);
	}
	*td_out = td;
	return 0;
}

void os_kill_helper_thread(struct os_helper_thread *td)
{
	pthread_cancel(td->handle);
	pthread_join(td->handle, NULL);
	free(td);
}

static void block_host_signals(int how)
{
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGWINCH);
	sigaddset(&set, SIGPIPE);
	sigaddset(&set, SIGPROF);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGCHLD);
	sigaddset(&set, SIGALRM);
	sigaddset(&set, SIGIO);
	sigaddset(&set, SIGUSR1);
	pthread_sigmask(how, &set, NULL);
}

/* A helper thread handles none of the kernel's signals. */
void os_fix_helper_thread_signals(void)
{
	block_host_signals(SIG_SETMASK);
}

/* A helper process must not take SIGWINCH and should die on INT/TERM. */
void os_fix_helper_signals(void)
{
	signal(SIGWINCH, SIG_IGN);
	signal(SIGINT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
}

/* ---- umid ---- */

#define UMID_LEN 64
static char umid[UMID_LEN];

int set_umid(char *name)
{
	if (strlen(name) > UMID_LEN - 1)
		return -LINUX_EINVAL;
	strlcpy(umid, name, sizeof(umid));
	return 0;
}

char *get_umid(void)
{
	return umid;
}

/* $TMPDIR/linoxs/<umid>/<name>; the umid defaults to the pid. */
int umid_file_name(char *name, char *buf, int len)
{
	const char *tmp = getenv("TMPDIR");
	int n;

	if (!umid[0])
		snprintf(umid, sizeof(umid), "%d", getpid());
	n = snprintf(buf, len, "%s/linoxs/%s/%s", tmp ? tmp : "/tmp", umid,
		     name);
	return n >= len ? -LINUX_EINVAL : 0;
}

/* ---- host information ---- */

/* Linux calls the architecture aarch64; Darwin's uname says arm64. */
void setup_machinename(char *machine_out)
{
	strcpy(machine_out, "aarch64");
}

void setup_hostinfo(char *buf, int len)
{
	struct utsname host;

	uname(&host);
	snprintf(buf, len, "%s %s %s %s %s", host.sysname, host.nodename,
		 host.release, host.version, host.machine);
}

int os_nr_cpus_online(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);

	return n > 0 ? (int)n : 1;
}

long os_getrandom(void *buf, unsigned long len, unsigned int flags)
{
	unsigned char *p = buf;
	unsigned long done = 0;

	(void)flags;
	while (done < len) {
		size_t chunk = len - done > 256 ? 256 : len - done;

		if (getentropy(p + done, chunk) < 0)
			return done ? (long)done : NEG_ERRNO();
		done += chunk;
	}
	return (long)done;
}

/* /proc/cpuinfo does not exist; the kernel only scans it for x86 flags. */
void get_host_cpu_features(int (*line_helper_func)(char *line))
{
	(void)line_helper_func;
}

/* The seccomp and ptrace probes of start_up.c test the stub path, which
 * linoxs replaces; the host checks it needs happen in main. */
void os_early_checks(void)
{
}

void os_check_bugs(void)
{
}

/* ---- output and exit ---- */

static void write_fd(int fd, const char *s, size_t n)
{
	while (n > 0) {
		ssize_t w = write(fd, s, n);

		if (w < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		s += w;
		n -= w;
	}
}

void um_early_printk(const char *s, unsigned int n)
{
	write_fd(1, s, n);
}

int linoxs_quiet;

void os_info_str(const char *msg)
{
	if (linoxs_quiet)
		return;
	/* not stdout: that is the program's, or an environment's channel */
	write_fd(2, msg, strlen(msg));
}

void os_warn_str(const char *msg)
{
	write_fd(2, msg, strlen(msg));
}

void os_exit(int code)
{
	exit(code);
}

void os_dump_core(void)
{
	sigset_t set;

	/* With "quiet" the kernel's own messages went to a null console. */
	if (linoxs_quiet) {
		static const char msg[] = "linoxs: the Linux kernel stopped on a fatal "
			"error (panic); run with --debug to see its messages\n";
		write_fd(2, msg, sizeof(msg) - 1);
	}

	signal(SIGSEGV, SIG_DFL);
	signal(SIGABRT, SIG_DFL);
	sigemptyset(&set);
	sigaddset(&set, SIGABRT);
	sigprocmask(SIG_UNBLOCK, &set, NULL);
	abort();
}

/* ---- layout (decision 0004, addendum 2) ---- */

unsigned long os_brk_start(void)
{
	return linoxs_image.image_end;
}

unsigned long os_top_address(void)
{
	return linoxs_image.top;
}

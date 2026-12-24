// SPDX-License-Identifier: GPL-2.0
/*
 * systemd in an environment (decision 0016), for `create --init systemd`. Our
 * init stays process 1. systemd runs in a PID namespace, with mounts, host name
 * and cgroups of its own, and believes that it is process 1 of a container.
 * sessions.c starts programs inside too.
 *
 * Nothing on the disk is changed for it: what makes no sense here is masked in
 * /run, which is new at each start.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#include "init.h"

struct sysd sysd = { .notify = -1 };
static int inner[5] = { -1, -1, -1, -1, -1 }, outer_pid = -1;
static const struct { const char *name; int type; } spaces[5] = {
	{ "pid", CLONE_NEWPID },	/* first: only for children */
	{ "mnt", CLONE_NEWNS }, { "uts", CLONE_NEWUTS }, { "ipc", CLONE_NEWIPC }, { "cgroup", CLONE_NEWCGROUP },
};

static const char *where(void)
{
	static const char *const at[] = { "/usr/lib/systemd/systemd", "/lib/systemd/systemd" };

	for (size_t i = 0; i < sizeof(at) / sizeof(*at); i++)
		if (!access(at[i], X_OK))
			return at[i];
	return NULL;
}

static void in_there(const char *prog) __attribute__((noreturn));
static void in_there(const char *prog)
{
	/* No modules or devices to look after, no consoles to log in at, and
	 * /tmp stays the disk's, with what is shared into it. */
	static const char *const masked[] = { "systemd-modules-load.service", "systemd-udevd.service",
		"systemd-udevd-kernel.socket", "systemd-udevd-control.socket", "systemd-udevd-varlink.socket",
		"systemd-udev-trigger.service", "systemd-udev-settle.service", "systemd-firstboot.service",
		"console-getty.service", "getty.target", "getty@tty1.service", "serial-getty@.service",
		"tmp.mount" };
	char path[256];
	int log = fcntl(2, F_DUPFD_CLOEXEC, 10);

	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) ||
	    mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL))
		goto bad;
	mkdir("/run", 0755);
	if (mount("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755"))
		goto bad;
	mkdir("/run/lock", 01777);
	chmod("/run/lock", 01777);
	mkdir("/run/systemd", 0755);
	mkdir("/run/systemd/system", 0755);
	for (size_t i = 0; i < sizeof(masked) / sizeof(*masked); i++) {
		snprintf(path, sizeof(path), "/run/systemd/system/%s", masked[i]);
		if (symlink("/dev/null", path))
			goto bad;
	}
	umount2("/sys/fs/cgroup", MNT_DETACH);
	if (mount("none", "/sys/fs/cgroup", "cgroup2", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL))
		goto bad;

	int null = open("/dev/null", O_RDWR);
	dup2(null, 0);
	dup2(log, 1);
	dup2(log, 2);
	for (int fd = 3; fd < 1024; fd++)
		if (fd != log)
			close(fd);
	for (int s = 1; s < 65; s++)
		signal(s, SIG_DFL);
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	chdir("/");
	umask(022);
	char *env[] = { "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "container=linoxs",
			"NOTIFY_SOCKET=@linoxs/systemd", "TERM=linux", NULL };
	char *argv[] = { (char *)prog, "--system", "--log-target=journal", "--show-status=0", NULL };
	execve(prog, argv, env);
bad:
	dprintf(log, "linoxs: starting systemd: %s\n", strerror(errno));
	_exit(1);
}

/* It says here when all is started */
static int listener(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX, .sun_path = "\0linoxs/systemd" };
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);

	if (s >= 0 && bind(s, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) +
						1 + strlen("linoxs/systemd")))) {
		close(s);
		return -1;
	}
	return s;
}

void systemd_start(void)
{
	const char *prog = where();

	sysd.state = SYSD_FAILED;
	if (!prog) {
		sysd.why = "systemd is not installed in this environment, so this runs without it.\n"
			   "Install it (Debian, Ubuntu: apt-get install systemd-sysv dbus; Fedora: "
			   "dnf install systemd), then use linoxs env stop";
		return;
	}
	sysd.why = "systemd did not start, so this runs without it; the log of the environment may say why";
	if (sysd.notify < 0)
		sysd.notify = listener();
	if (outer_pid < 0)
		outer_pid = open("/proc/self/ns/pid", O_RDONLY | O_CLOEXEC);
	if (sysd.notify < 0 || outer_pid < 0)
		return;
	/* It takes the host name from there; images have their maker's in it. */
	char name[256] = "";
	gethostname(name, sizeof(name) - 1);
	FILE *f = fopen("/etc/hostname", "we");
	if (f) {
		fprintf(f, "%s\n", name);
		fclose(f);
	}
	unsigned long flags = SIGCHLD;
	for (int i = 0; i < 5; i++)
		flags |= (unsigned long)spaces[i].type;
	sysd.pid = (pid_t)syscall(SYS_clone, flags, NULL, NULL, NULL, 0);
	if (sysd.pid == 0)
		in_there(prog);
	if (sysd.pid < 0)
		return;
	for (int i = 0; i < 5; i++) {
		char p[64];
		if (inner[i] >= 0)
			close(inner[i]);
		snprintf(p, sizeof(p), "/proc/%d/ns/%s", (int)sysd.pid, spaces[i].name);
		inner[i] = open(p, O_RDONLY | O_CLOEXEC);
	}
	sysd.state = SYSD_STARTING;
	sysd.until = sysd_now() + 60000;
}

/* Programs may run now. systemd goes on telling how it is, also while it shuts
 * down. If nobody read that, it would fill the socket, and then wait for ever. */
void systemd_up(void)
{
	sysd.state = SYSD_UP;
	close(sysd.notify);
	sysd.notify = -1;
}

/* Something came on sysd.notify */
void systemd_news(void)
{
	char b[4096];
	ssize_t n;

	while (sysd.state == SYSD_STARTING && (n = recv(sysd.notify, b, sizeof(b) - 1, 0)) > 0) {
		b[n] = 0;
		say("systemd says: %s", b);
		if (!strncmp(b, "READY=1", 7) || strstr(b, "\nREADY=1"))
			systemd_up();
	}
}

/* fork, as a child of ours that lives in systemd's PID namespace */
pid_t systemd_fork(void)
{
	pid_t p;

	if (sysd.state != SYSD_UP || setns(inner[0], CLONE_NEWPID))
		return fork();
	p = fork();
	if (p)
		setns(outer_pid, CLONE_NEWPID);
	return p;
}

/* In that child: the rest */
int systemd_enter(void)
{
	if (sysd.state != SYSD_UP)
		return 0;
	for (int i = 1; i < 5; i++)
		if (setns(inner[i], spaces[i].type))
			return -1;
	return 0;
}

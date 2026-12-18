// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-init: /init of the linoxs initramfs. Sets up the world for one
 * program from `linoxs run`, runs it, and powers off with its exit status.
 *
 * The CLI passes everything on the kernel command line; the kernel hands
 * name=value words it does not know to init as environment:
 *
 *   LINOXS_ARGV  program and arguments           (required)
 *   LINOXS_ENV   environment for the program
 *   LINOXS_VOL   host directories: HOST:GUEST[:ro]
 *   LINOXS_ROOT  host directory to use as / (overlaid on tmpfs, so writes
 *                stay in the guest); none: an empty tmpfs root
 *   LINOXS_CWD   working directory inside
 *   LINOXS_HOSTFD which of fds 0-2 are /dev/hostfdN (the host's own fd,
 *                with pipe semantics) rather than the console tty (tty0)
 *   LINOXS_DEBUG 1: say what init does, on stderr
 *
 * Lists are comma-separated; each element is percent-encoded (the command
 * line is split on spaces and has no other quoting the CLI can rely on).
 *
 * Exit status: the program's, or 128+N if signal N killed it; 127 when the
 * program cannot be found, 126 when it cannot be executed (as shells do).
 * It reaches the host through /proc/exitcode (arch/um/kernel/exitcode.c).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int debug;
static volatile pid_t child;

static void say(const char *fmt, ...)
{
	va_list ap;

	if (!debug)
		return;
	va_start(ap, fmt);
	fputs("linoxs-init: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static void finish(int status)
{
	char buf[16];
	int fd;

	sync();
	fd = open("/proc/exitcode", O_WRONLY);
	if (fd >= 0) {
		snprintf(buf, sizeof(buf), "%d", status);
		write(fd, buf, strlen(buf));
		close(fd);
	}
	reboot(RB_POWER_OFF);
	_exit(status);
}

static void die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("linoxs: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	finish(125);
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

/* Split a LINOXS_* list into decoded, NULL-terminated elements. */
static char **decode_list(const char *s)
{
	size_t n = 1, k = 0;
	char **v;

	if (!s || !*s) {
		v = calloc(1, sizeof(*v));
		return v;
	}
	for (const char *p = s; *p; p++)
		n += *p == ',';
	v = calloc(n + 1, sizeof(*v));
	while (1) {
		const char *end = strchr(s, ',');
		size_t len = end ? (size_t)(end - s) : strlen(s);
		char *out = malloc(len + 1), *o = out;
		for (size_t i = 0; i < len; i++) {
			if (s[i] == '%' && i + 2 < len &&
			    hexval(s[i + 1]) >= 0 && hexval(s[i + 2]) >= 0) {
				*o++ = (char)(hexval(s[i + 1]) << 4 | hexval(s[i + 2]));
				i += 2;
			} else {
				*o++ = s[i];
			}
		}
		*o = 0;
		v[k++] = out;
		if (!end)
			break;
		s = end + 1;
	}
	return v;
}

static void mkdirs(const char *path, mode_t mode)
{
	char buf[4096];

	snprintf(buf, sizeof(buf), "%s", path);
	for (char *p = buf + 1; *p; p++) {
		if (*p == '/') {
			*p = 0;
			mkdir(buf, mode);
			*p = '/';
		}
	}
	mkdir(buf, mode);
}

static void must_mount(const char *src, const char *dst, const char *type,
		       unsigned long flags, const char *data)
{
	say("mount %s %s on %s%s%s", type, src, dst, data ? " -o " : "", data ? data : "");
	if (mount(src, dst, type, flags, data))
		die("mount %s on %s: %s", data && !strcmp(type, "hostfs") ? data : src,
		    dst, strerror(errno));
}

/*
 * fds 0-2 for us and the program: those listed in LINOXS_HOSTFD are the
 * host's own fds (/dev/hostfdN); the rest are con0, /dev/tty0, the console
 * tty on the user's terminal. (Not /dev/console: in quiet mode that is
 * tty1, a null channel, so kernel messages go nowhere.)
 */
static void setup_stdio(void)
{
	const char *hfd = getenv("LINOXS_HOSTFD");

	for (int fd = 0; fd < 3; fd++) {
		char want[2] = { (char)('0' + fd), 0 }, dev[32];
		int f;

		if (hfd && strstr(hfd, want))
			snprintf(dev, sizeof(dev), "/dev/hostfd%d", fd);
		else
			snprintf(dev, sizeof(dev), "/dev/tty0");
		f = open(dev, (fd == 0 ? O_RDONLY : O_WRONLY) | O_NOCTTY);
		if (f < 0)
			continue;
		if (f != fd) {
			dup2(f, fd);
			close(f);
		}
	}
}

static void forward(int sig)
{
	if (child > 0)
		kill(child, sig);
}

int main(void)
{
	char **argv, **env, **vols;
	const char *root = getenv("LINOXS_ROOT"), *cwd = getenv("LINOXS_CWD");
	int status;

	debug = getenv("LINOXS_DEBUG") && !strcmp(getenv("LINOXS_DEBUG"), "1");
	argv = decode_list(getenv("LINOXS_ARGV"));
	env = decode_list(getenv("LINOXS_ENV"));
	vols = decode_list(getenv("LINOXS_VOL"));
	if (!argv[0])
		die("no program to run (LINOXS_ARGV is empty)");

	mkdir("/dev", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	setup_stdio();

	/* The new root */
	mkdir("/newroot", 0755);
	if (root && *root) {
		char **r = decode_list(root);
		mkdir("/lower", 0755);
		mkdir("/rw", 0755);
		must_mount("none", "/lower", "hostfs", MS_RDONLY, r[0]);
		must_mount("tmpfs", "/rw", "tmpfs", 0, "mode=0755");
		mkdir("/rw/upper", 0755);
		mkdir("/rw/work", 0755);
		must_mount("overlay", "/newroot", "overlay", 0,
			   "lowerdir=/lower,upperdir=/rw/upper,workdir=/rw/work");
	} else {
		must_mount("tmpfs", "/newroot", "tmpfs", 0, "mode=0755");
	}
	static const char *const dirs[] = { "dev", "proc", "sys", "tmp", "etc", "root" };
	for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		char p[64];
		snprintf(p, sizeof(p), "/newroot/%s", dirs[i]);
		mkdir(p, 0755);
	}
	chmod("/newroot/tmp", 01777);
	must_mount("devtmpfs", "/newroot/dev", "devtmpfs", 0, NULL);
	must_mount("proc", "/newroot/proc", "proc", 0, NULL);
	must_mount("sysfs", "/newroot/sys", "sysfs", 0, NULL);
	must_mount("tmpfs", "/newroot/tmp", "tmpfs", 0, "mode=1777");

	for (char **v = vols; *v; v++) {
		char *spec = strdup(*v), *guest, *opt;
		unsigned long flags = 0;
		char dst[4096];

		guest = strchr(spec, ':');
		if (!guest)
			die("bad volume %s (want HOST:GUEST[:ro])", *v);
		*guest++ = 0;
		opt = strchr(guest, ':');
		if (opt) {
			*opt++ = 0;
			if (!strcmp(opt, "ro"))
				flags |= MS_RDONLY;
			else if (strcmp(opt, "rw"))
				die("bad volume option %s", opt);
		}
		snprintf(dst, sizeof(dst), "/newroot%s", guest);
		mkdirs(dst, 0755);
		must_mount("none", dst, "hostfs", flags, spec);
	}

	if (chdir("/newroot") || chroot("/newroot") || chdir("/"))
		die("chroot: %s", strerror(errno));
	setup_stdio();	/* again, from the new root's /dev, for ttyname() */
	if (cwd && *cwd) {
		char **c = decode_list(cwd);
		if (chdir(c[0]))
			say("chdir %s: %s; staying in /", c[0], strerror(errno));
	}

	struct sigaction sa = { 0 };
	sa.sa_handler = forward;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGQUIT, &sa, NULL);

	int pfd[2];
	pipe2(pfd, O_CLOEXEC);
	child = fork();
	if (child < 0)
		die("fork: %s", strerror(errno));
	if (child == 0) {
		struct sigaction dfl = { 0 };
		dfl.sa_handler = SIG_DFL;
		for (int s = 1; s < 32; s++)
			sigaction(s, &dfl, NULL);
		setsid();
		if (isatty(0))
			ioctl(0, TIOCSCTTY, 1);
		say("exec %s", argv[0]);
		execvpe(argv[0], argv, env);
		int e = errno;
		write(pfd[1], &e, sizeof(e));
		_exit(e == ENOENT || e == ENOTDIR ? 127 : 126);
	}
	close(pfd[1]);
	int e;
	if (read(pfd[0], &e, sizeof(e)) == sizeof(e))
		fprintf(stderr, "linoxs: %s: %s\n", argv[0], strerror(e));

	/* Reap everything (we are pid 1) until the program itself exits. */
	while (1) {
		pid_t p = wait(&status);
		if (p == child)
			break;
		if (p < 0 && errno != EINTR)
			die("wait: %s", strerror(errno));
	}
	say("program exited, status 0x%x", status);
	finish(WIFEXITED(status) ? WEXITSTATUS(status) :
	       WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 125);
}

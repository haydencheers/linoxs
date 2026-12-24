// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs: the command-line front end.
 *
 *   linoxs run [OPTIONS] [--] PROGRAM [ARGS...]
 *
 * This file: options, and runs that leave nothing behind. Environments,
 * which keep their changes, are env.c's.
 *
 * Builds a kernel command line for one program and execs linoxs-vm (the
 * macOS host with the Linux kernel loaded into it). The guest's /init
 * (guest/init/linoxs-init.c) reads the LINOXS_* words, sets up the guest's
 * root and mounts, runs the program, and powers off with its exit status,
 * which becomes linoxs-vm's, and so this command's.
 *
 * A separate program on purpose: it links no kernel or host-layer code
 * (DESIGN, licensing). Its own licence is the owner's choice; GPL-2.0 like
 * the rest of the repository until then.
 */
#include <errno.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <sys/wait.h>

#include "cli.h"

#define CMDLINE_MAX 4000	/* UML COMMAND_LINE_SIZE is 4096 */

static const char *usage_text =
	"usage: linoxs run [OPTIONS] IMAGE [PROGRAM [ARGS...]]\n"
	"       linoxs run [OPTIONS] [--] ./PROGRAM [ARGS...]\n"
	"\n"
	"IMAGE is a container image, as in docker run; ./PROGRAM a Linux program\n"
	"on this Mac. The options are docker run's where it has them, and take\n"
	"its forms: --name=value, -it, -p8080:80.\n"
	"\n"
	"Environments: named Linux systems that keep their changes\n"
	"       linoxs environment new NAME IMAGE [--size SIZE] [OPTIONS]   (or: env new)\n"
	"                                with --init systemd, services run in it too;\n"
	"                                with --mac-files, your home folder and drives.\n"
	"                                linoxs env ... is the home for all of the below\n"
	"       linoxs env run [OPTIONS] NAME [PROGRAM [ARGS...]]\n"
	"       linoxs shell NAME        a shell in it\n"
	"       linoxs up [--yes] [PROGRAM...]    the environment that the file linoxs.conf\n"
	"                                of this project describes: make it, then a shell\n"
	"       linoxs gui [OPTIONS] NAME PROGRAM [ARGS...]\n"
	"                                a program with windows, as windows of the Mac\n"
	"       linoxs apps [OPTIONS] NAME    all its programs with windows as Mac apps,\n"
	"                                for Spotlight: in ~/Applications/Linux, where\n"
	"                                they follow what is installed; --rm: undo it\n"
	"       linoxs ssh NAME [COMMAND]     the same over SSH, for what needs it. With\n"
	"                                linoxs ssh --config (one line in ~/.ssh/config)\n"
	"                                editors know it as NAME.linoxs\n"
	"       linoxs desktop new NAME xfce|plasma|gnome    a whole Linux desktop\n"
	"                                in one window: linoxs desktop [-e VAR=VALUE] NAME\n"
	"                                opens it\n"
	"       linoxs ls                list them\n"
	"       linoxs env start NAME    keep it running until linoxs env stop\n"
	"       linoxs env stop NAME...  end its programs and shut it down\n"
	"       linoxs env rm [-f] NAME...    delete it and everything in it\n"
	"       linoxs copy NAME NEWNAME      the same again under another name\n"
	"       linoxs backup NAME FILE       save it in a .tar.gz file (- for\n"
	"                                     standard output)\n"
	"       linoxs restore FILE NAME      make an environment from one\n"
	"\n"
	"Containers, as docker's: kept until linoxs rm, or with --rm until they end\n"
	"       linoxs run -d [--rm] [--name NAME] [OPTIONS] IMAGE [PROGRAM [ARGS...]]\n"
	"       linoxs create [--name NAME] [OPTIONS] IMAGE [PROGRAM [ARGS...]]\n"
	"       linoxs ps [-a] [-q]      list them\n"
	"       linoxs ps --in NAME      what runs inside NAME, and its memory: programs, or\n"
	"                                the services of a Compose project (compose-PROJECT)\n"
	"       linoxs logs [-f] [-n LINES] [-t] NAME\n"
	"       linoxs exec [-it] [-d] [-e, -u, -w] NAME PROGRAM [ARGS...]\n"
	"       linoxs cp NAME:PATH PATH, or PATH NAME:PATH    copy files out of it, or\n"
	"                                into it; also if it is stopped\n"
	"       linoxs share [--ro] NAME DIR    a Mac folder in it, at the same path, until\n"
	"                                it stops (one that runs)\n"
	"       linoxs inspect [-f FORMAT] NAME...    all about it; images and volumes too\n"
	"       linoxs start, stop, restart, kill, wait, attach, port, rename, rm, top,\n"
	"              pause, unpause, stats        (linoxs stats: those that run)\n"
	"       linoxs update [-m SIZE] [--cpus N] [--restart POLICY] [--[no-]mac-files] NAME...\n"
	"       linoxs update --size SIZE NAME    a larger disk, for one that is stopped\n"
	"       linoxs autostart on|off  start those with --restart always or\n"
	"                                unless-stopped when you log in\n"
	"       linoxs system df         what takes room on the Mac\n"
	"       linoxs system prune, image prune, volume prune   delete what nothing uses\n"
	"       linoxs tag IMAGE NAME    another name for an image\n"
	"       linoxs container prune   delete those that have stopped\n"
	"       linoxs diff NAME         files changed, added or deleted since its image\n"
	"\n"
	"Compose and networks\n"
	"       linoxs compose [-f FILE] [-p NAME] up [-d] [--build] | down [-v] | ps | logs [-f] [SERVICE]\n"
	"              | exec SERVICE PROGRAM [ARGS...] | stop | start | restart | build | config\n"
	"                                a compose.yaml's services, in one machine for\n"
	"                                the project; build: with linoxs build\n"
	"       linoxs network create [--subnet A.B.C.0/24] NAME | ls | inspect NAME |\n"
	"              connect [--alias NAME] [--ip ADDRESS] NET NAME | disconnect NET NAME |\n"
	"              rm NAME | prune\n"
	"                                containers and environments with --network NAME\n"
	"                                reach each other by name\n"
	"\n"
	"Images\n"
	"       linoxs build [-t NAME] [-f Dockerfile] [OPTIONS] DIR|-    build an image from\n"
	"                                a Dockerfile, with BuildKit (linoxs build --help)\n"
	"       linoxs pull [--platform linux/amd64] IMAGE   fetch an image (again)\n"
	"       linoxs load FILE IMAGE   add an OCI image archive to the store\n"
	"       linoxs images            list the store (~/.linoxs, or LINOXS_HOME)\n"
	"       linoxs rmi IMAGE...      remove images from the store\n"
	"       linoxs history IMAGE     the steps that it was built in\n"
	"       linoxs export NAME       all files of a container or environment, as a tar\n"
	"                                file: -o FILE, or to a program\n"
	"       linoxs volume create [--size SIZE] NAME | ls [-q] | rm NAME... |\n"
	"              update --size SIZE NAME    a larger one\n"
	"       linoxs login [-u USER] [--password-stdin] [REGISTRY]\n"
	"                                for private images; saved in the macOS keychain\n"
	"       linoxs logout [REGISTRY] (default for both: Docker Hub)\n"
	"       linoxs save [-o FILE] IMAGE...    images as an OCI archive, for docker load\n"
	"       linoxs import [-c CHANGE] [-m MESSAGE] FILE|- IMAGE    a tar of files as an image\n"
	"       linoxs push [-q] IMAGE   to its registry\n"
	"       linoxs info [-f FORMAT]  what there is, and the machine\n"
	"       linoxs version           linoxs's own, one line\n"
	"\n"
	"Run a Linux arm64 program or a container image under linoxs.\n"
	"\n"
	"An environment starts with the first program run in it and stops after\n"
	"the last; programs run at the same time share it. Options given to\n"
	"create are kept for every run. PROGRAM is a path in the environment and\n"
	"runs without the image's entrypoint (as docker exec).\n"
	"\n"
	"  -v, --volume HOST:GUEST[:ro]  make a directory or file of the Mac visible\n"
	"  -v, --volume NAME:GUEST[:ro]  a named volume, made if it is new: keeps its\n"
	"                                data, and Linux owners (linoxs volume ls)\n"
	"                                inside; also --mount type=bind,source=HOST,\n"
	"                                target=GUEST[,readonly]\n"
	"      --tmpfs GUEST[:OPTIONS]   an empty directory in memory\n"
	"  -e, --env NAME[=VALUE]        set a variable for the program (NAME\n"
	"                                alone: its value here, if set)\n"
	"      --env-file FILE           variables from FILE, one NAME[=VALUE]\n"
	"                                per line, as docker --env-file\n"
	"  -w, --workdir DIR             working directory inside (default: the\n"
	"                                image's, else the current directory,\n"
	"                                which is mounted at the same path)\n"
	"      --no-cwd                  do not mount the current directory\n"
	"  -u, --user USER[:GROUP]       run as USER (name or uid; default: the\n"
	"                                image's user, else root)\n"
	"      --entrypoint PROGRAM      replace the image's entrypoint (\"\" for\n"
	"                                none); drops the image's command\n"
	"  -h, --hostname NAME           the host name inside\n"
	"      --add-host NAME:ADDRESS   a line for /etc/hosts (host-gateway: the\n"
	"                                Mac, which is also host.docker.internal)\n"
	"      --cap-drop, --cap-add, --dns, --dns-option, --dns-search,\n"
	"      --domainname, --group-add, --pids-limit, --read-only,\n"
	"      --security-opt, --shm-size, --sysctl, --ulimit, --umask\n"
	"                                as docker's\n"
	"      --stop-signal, --stop-timeout, --cidfile, --health-cmd,\n"
	"      --health-interval, --health-retries, --health-start-interval,\n"
	"      --health-start-period, --health-timeout, --no-healthcheck\n"
	"                                as docker's, for containers\n"
	"      --rm (without --name or -d), -i, -t, --init, --privileged, --label\n"
	"                                accepted for docker's sake: without effect,\n"
	"                                as it is so already or has no meaning here\n"
	"      --image IMAGE             the same as IMAGE as the first word, e.g.\n"
	"                                alpine:3;\n"
	"                                pulled if it is not in the store. The\n"
	"                                current directory is not mounted, and\n"
	"                                PROGRAM is a path in the image\n"
	"      --root DIR                host directory with a Linux root file\n"
	"                                system (for dynamically linked programs);\n"
	"                                writes go to memory, not to DIR; its\n"
	"                                image's settings (DIR/.linoxs/, from\n"
	"                                tools/m5/image-config.sh) apply: its\n"
	"                                variables, working directory, user,\n"
	"                                entrypoint and command\n"
	"  -p, --publish [[ADDR:]HOST:]GUEST[/tcp|/udp]\n"
	"                                forward port HOST on ADDR (default: this\n"
	"                                Mac only, not all interfaces as docker;\n"
	"                                0.0.0.0 = all) to port GUEST inside; both\n"
	"                                can be ranges, 8000-8010. Without HOST: a\n"
	"                                free port\n"
	"  -P, --publish-all             each TCP port that the image names, at a\n"
	"                                free port of the Mac (linoxs port NAME)\n"
	"      --no-net, --network none  no network (default: outbound access\n"
	"                                through a userspace NAT, linoxs-net)\n"
	"  -m, --mem SIZE                guest memory (default 512M; 2G for an\n"
	"                                environment)\n"
	"      --cpus N                  number of CPUs (default: as many as the\n"
	"                                Mac has performance cores)\n"
	"      --platform linux/amd64    the image's x86-64 version, under QEMU: for\n"
	"                                compatibility only, several times slower\n"
	"                                (also for pull and create)\n"
	"      --debug                   show kernel and init messages\n"
	"\n"
	"As in docker run, the image's entrypoint runs with ARGS, or with the\n"
	"image's command if no PROGRAM is given. PROGRAM with a '/' is a host\n"
	"path (mounted read-only if it is outside the current directory) when\n"
	"there is no entrypoint; without one, it is looked up in the guest's PATH.\n"
	"\n"
	"Environment: LINOXS_VM, LINOXS_KERNEL, LINOXS_INITRD, LINOXS_NET_HELPER\n"
	"override where linoxs-vm, the kernel image, the initramfs and the\n"
	"network helper are found.\n";

int fail_status = 125;

void fail(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("linoxs: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(fail_status);
}

/* ---- a growable string ---- */

void put(struct buf *b, const void *s, size_t n)
{
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		b->s = realloc(b->s, b->cap);
		if (!b->s)
			fail("out of memory");
	}
	memcpy(b->s + b->len, s, n);
	b->len += n;
	b->s[b->len] = 0;
}

void puts_(struct buf *b, const char *s)
{
	put(b, s, strlen(s));
}

/* Percent-encode one list element: the kernel splits its command line on
 * whitespace and the guest splits lists on commas. */
static void put_enc(struct buf *b, const char *s)
{
	static const char ok[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
				 "0123456789-._~/:+@=";
	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;
		if (c && strchr(ok, c)) {
			put(b, (const char *)&c, 1);
		} else {
			char hex[4];
			snprintf(hex, sizeof(hex), "%%%02X", c);
			put(b, hex, 3);
		}
	}
}

void add(struct list *l, const char *s)
{
	l->v = realloc(l->v, (size_t)(l->n + 1) * sizeof(*l->v));
	if (!l->v)
		fail("out of memory");
	l->v[l->n++] = s;
}

void put_list(struct buf *b, const char *name, const struct list *l)
{
	if (!l->n)
		return;
	puts_(b, " ");
	puts_(b, name);
	puts_(b, "=");
	for (int i = 0; i < l->n; i++) {
		if (i)
			puts_(b, ",");
		put_enc(b, l->v[i]);
	}
}

char *absolute(const char *path)
{
	char *r = realpath(path, NULL);

	if (!r)
		fail("%s: %s", path, strerror(errno));
	return r;
}

char *xasprintf(const char *fmt, ...)
{
	va_list ap;
	char *s;

	va_start(ap, fmt);
	if (vasprintf(&s, fmt, ap) < 0)
		fail("out of memory");
	va_end(ap);
	return s;
}

/* Is path at or below dir? */
static int under(const char *path, const char *dir)
{
	size_t n = strlen(dir);

	if (!strcmp(dir, "/"))
		return 1;
	return !strncmp(path, dir, n) && (path[n] == '/' || path[n] == 0);
}

/* The directory this program is in. */
const char *exe_dir(void)
{
	static char *dir;
	char exe[PATH_MAX];
	uint32_t sz = sizeof(exe);

	if (!dir) {
		if (_NSGetExecutablePath(exe, &sz))
			fail("executable path too long");
		dir = absolute(exe);
		*strrchr(dir, '/') = 0;
	}
	return dir;
}

/* Files the CLI needs, next to it or where the repository builds them. */
char *find_file(const char *env, const char *rel)
{
	const char *e = getenv(env);
	char *p;

	if (e && *e)
		return absolute(e);
	p = xasprintf("%s/%s", exe_dir(), rel);
	if (access(p, R_OK))
		fail("%s not found (set %s)", p, env);
	return absolute(p);
}

/*
 * Set NAME=VALUE in an environment list, replacing NAME if it is there.
 * A bare NAME takes the value from our own environment, or is left out
 * if we have none (docker run's -e NAME and --env-file rule).
 */
void env_set(struct list *l, const char *kv, const char *what)
{
	const char *eq = strchr(kv, '=');
	size_t n = eq ? (size_t)(eq - kv) : strlen(kv);

	if (!n || strcspn(kv, " \t") < n)
		fail("%s %s: want NAME=VALUE", what, kv);
	if (!eq) {
		const char *v = getenv(kv);
		if (!v)
			return;
		kv = xasprintf("%s=%s", kv, v);
	}
	for (int k = 0; k < l->n; k++)
		if (!strncmp(l->v[k], kv, n + 1)) {
			l->v[k] = (char *)kv;
			return;
		}
	add(l, kv);
}

/* docker's env-file format: NAME=VALUE or NAME per line, taken literally
 * (no quotes or expansion); blank lines and lines starting with # skipped. */
void env_file(struct list *l, const char *path)
{
	FILE *f = fopen(path, "r");
	char line[8192];
	int ln = 0;

	if (!f)
		fail("--env-file %s: %s", path, strerror(errno));
	while (fgets(line, sizeof(line), f)) {
		ln++;
		size_t len = strlen(line);
		if (len && line[len - 1] == '\n')
			line[--len] = 0;
		else if (!feof(f))
			fail("%s:%d: line too long", path, ln);
		if (len && line[len - 1] == '\r')
			line[--len] = 0;
		char *p = line;
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p || *p == '#')
			continue;
		env_set(l, strdup(p), xasprintf("%s:%d:", path, ln));
	}
	fclose(f);
}

/* The first line of PATH without its newline, or NULL if there is none. */
char *read_line(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[4096];

	if (!f)
		return NULL;
	char *r = fgets(line, sizeof(line), f) ? strdup(line) : NULL;
	fclose(f);
	if (r)
		r[strcspn(r, "\n")] = 0;
	return r && *r ? r : NULL;
}

/* Arguments from PATH, each ending in a NUL byte; none if it is missing. */
void read_args(const char *path, struct list *l)
{
	FILE *f = fopen(path, "r");
	char *a = NULL;
	size_t cap = 0;
	ssize_t n;

	if (!f)
		return;
	while ((n = getdelim(&a, &cap, 0, f)) > 0) {
		if (a[n - 1] != 0)
			fail("%s: last argument has no NUL", path);
		add(l, strdup(a));
	}
	free(a);
	fclose(f);
}

/* Ask linoxs-image for IMAGE's directory; it pulls the image if needed. */
char *image_dir(const char *image, const char *platform)
{
	char *helper = xasprintf("%s/linoxs-image", exe_dir());
	int p[2], st;

	if (pipe(p))
		fail("pipe: %s", strerror(errno));
	pid_t pid = fork();
	if (pid < 0)
		fail("fork: %s", strerror(errno));
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);
		dup2(null, 0);	/* our stdin is the program's */
		dup2(p[1], 1);
		close(p[0]);
		close(p[1]);
		if (platform)
			execl(helper, helper, "resolve", "--platform", platform, image, (char *)NULL);
		else
			execl(helper, helper, "resolve", image, (char *)NULL);
		fprintf(stderr, "linoxs: %s: %s\n", helper, strerror(errno));
		_exit(125);
	}
	close(p[1]);
	FILE *f = fdopen(p[0], "r");
	char line[PATH_MAX];
	char *dir = fgets(line, sizeof(line), f) ? strdup(line) : NULL;
	fclose(f);
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	if (!WIFEXITED(st) || WEXITSTATUS(st) || !dir)
		exit(fail_status);	/* it has said why */
	dir[strcspn(dir, "\n")] = 0;
	return dir;
}

/* --cpus N. Docker takes shares of a CPU too ("1.5"): the next whole one. */
int cpu_count(const char *s)
{
	int n = 0, cores = 0;
	size_t len = sizeof(n);
	char *end;

	if (s) {
		double d = strtod(s, &end);
		long v = (long)d + (d > (long)d);

		if (!*s || *end || !(d > 0 && d <= 32))
			fail("--cpus %s: want a number up to 32", s);
		len = sizeof(cores);
		if (!sysctlbyname("hw.logicalcpu", &cores, &len, NULL, 0) && v > cores)
			fail("--cpus %s: this Mac has %d", s, cores);
		return (int)v;
	}
	if (sysctlbyname("hw.perflevel0.logicalcpu", &n, &len, NULL, 0) || n < 1)
		n = 1;
	return n;
}

const char *image_arch(const char *dir)
{
	char *a = read_line(xasprintf("%s/arch", dir));
	return a && *a ? a : "arm64";
}

/* An amd64 image runs under QEMU (decision 0022); docker's warning when it
 * was not asked for, as an image that has only amd64 is not pulled without
 * --platform, but one tagged here may be. */
void image_platform(struct opts *o, const char *dir)
{
	if (strcmp(image_arch(dir), "amd64"))
		return;
	o->emulate = "amd64";
	if (!o->platform)
		fprintf(stderr, "WARNING: The requested image's platform (linux/amd64) does not match the detected "
			"host platform (linux/arm64/v8) and no specific platform was requested\n");
}

static unsigned long long mac_memory(void)
{
	unsigned long long all = 0;
	size_t n = sizeof(all);

	sysctlbyname("hw.memsize", &all, &n, NULL, 0);
	return all;
}

void kernel_words(struct buf *cmd, const char *mem, const char *cpus, const char *emulate)
{
	int amd64 = emulate && !strcmp(emulate, "amd64");
	char *initrd = amd64 ? find_file("LINOXS_INITRD_AMD64", "../guest/initramfs-amd64.cpio")
			     : find_file("LINOXS_INITRD", "../guest/initramfs.cpio");

	if (strchr(initrd, ' '))
		fail("%s: the initramfs path must not contain spaces", initrd);
	puts_(cmd, "mem=");
	puts_(cmd, mem);
	/* Address space for the memory that programs share with the GPU
	 * (docs/gpu.md): twice what linoxs-gpu gives them, a quarter of the
	 * Mac's memory. It takes none until then. */
	puts_(cmd, xasprintf(" window=%lluM", mac_memory() / 2 >> 20));
	puts_(cmd, xasprintf(" ncpus=%d", cpu_count(cpus)));
	/* With several CPUs, starting and stopping waits several times until each
	 * has passed a quiet point; ask them instead of waiting for their ticks
	 * (about 90 ms less for a short run). */
	puts_(cmd, " rcupdate.rcu_expedited=1");
	puts_(cmd, " initrd=");
	puts_(cmd, initrd);
	if (amd64)
		puts_(cmd, " LINOXS_ARCH=amd64");
}

/*
 * Largest packet between the guest and linoxs-net. It only travels through a
 * socket, so large ones save system calls and TCP processing: measured, 5
 * times the speed of 1500 out of the guest and 2 times into it. Not larger:
 * slirp's TCP window is 64 KiB and must hold two. The driver's receive
 * buffer is 32 KiB (os-linoxs/net.c).
 */
#define NET_MTU 32752

void boot(struct buf *cmd, const struct opts *o, int keeper)
{
	char *vm = find_file("LINOXS_VM", "linoxs-vm");
	char *kernel = find_file("LINOXS_KERNEL", "../uml-linoxs/linux.elf");

	if (cmd->len > CMDLINE_MAX)
		fail("arguments too long for the kernel command line (%zu bytes, max %d)",
		     cmd->len, CMDLINE_MAX);

	/*
	 * Network: a datagram socketpair carries Ethernet frames between the
	 * kernel's eth0 (os-linoxs/net.c) and the userspace NAT, a separate
	 * process that ends when we do (it watches our pid, which linoxs-vm
	 * keeps: we exec it).
	 */
	if (o->no_net && o->ports.n)
		fail("--publish needs the network, and --no-net or --network none turns it off");
	if (!o->no_net) {
		const char *e = getenv("LINOXS_NET_HELPER");
		char *helper = e && *e ? strdup(e) : xasprintf("%s/linoxs-net", exe_dir());
		int sv[2], rp[2];

		if (access(helper, X_OK)) {
			if (o->ports.n)
				fail("--publish needs the network helper %s", helper);
			if (o->debug)
				fprintf(stderr, "linoxs: no network: %s not found\n", helper);
		} else if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) || pipe(rp)) {
			fail("socketpair: %s", strerror(errno));
		} else {
			int big = 4 << 20, ntcp = 0;
			static struct port tcp[MAX_TCP_PORTS];
			struct list udp = { 0 };
			publish(&o->ports, &udp, tcp, &ntcp);
			for (int k = 0; k < 2; k++) {
				setsockopt(sv[k], SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
				setsockopt(sv[k], SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
			}
			pid_t parent = getpid(), pid = fork();
			if (pid < 0)
				fail("fork: %s", strerror(errno));
			if (pid == 0) {
				struct list h = { 0 };
				close(sv[0]);
				close(rp[0]);
				if (keeper) {
					int null = open("/dev/null", O_RDWR);
					dup2(null, 0);
					dup2(null, 1);
				}
				add(&h, helper);
				add(&h, "--ready");
				add(&h, xasprintf("%d", rp[1]));
				add(&h, "--fd");
				add(&h, xasprintf("%d", sv[1]));
				add(&h, "--mtu");
				add(&h, xasprintf("%d", NET_MTU));
				add(&h, "--parent");
				add(&h, xasprintf("%d", (int)parent));
				for (int k = 0; k < udp.n; k++) {
					add(&h, "-p");
					add(&h, udp.v[k]);
				}
				for (char *j = getenv("LINOXS_NET_JOIN") ? strdup(getenv("LINOXS_NET_JOIN")) : NULL,
				     *one = j ? strsep(&j, "\n") : NULL; one; one = j ? strsep(&j, "\n") : NULL) {
					add(&h, "--network");	/* network.c */
					add(&h, one);
				}
				if (getenv("LINOXS_NET_CTL")) {	/* the keeper's: ports by themselves */
					add(&h, "--control");
					add(&h, getenv("LINOXS_NET_CTL"));
				}
				add(&h, NULL);
				setsid();	/* our ^C is for the program, not for it */
				execv(helper, (char *const *)h.v);
				fprintf(stderr, "linoxs: %s: %s\n", helper, strerror(errno));
				_exit(127);
			}
			close(sv[1]);
			close(rp[1]);
			/* Fail fast, as docker run does: wait until the helper
			 * says every -p is listening; it has printed why if not. */
			char ok;
			ssize_t rn;
			while ((rn = read(rp[0], &ok, 1)) < 0 && errno == EINTR)
				;
			close(rp[0]);
			if (rn != 1) {
				int st;
				waitpid(pid, &st, 0);
				fail("network setup failed");
			}
			fcntl(sv[0], F_SETFD, 0);	/* linoxs-vm keeps it */
			char w[80];
			snprintf(w, sizeof(w), " linoxs_net=%d linoxs_net_mtu=%d LINOXS_NET=1",
				 sv[0], NET_MTU);
			puts_(cmd, w);
			const char *sep = " linoxs_ports=";
			for (int k = 0; k < ntcp; k++) {
				fcntl(tcp[k].fd, F_SETFD, 0);
				snprintf(w, sizeof(w), "%s%d:%d", sep, tcp[k].fd, tcp[k].guest);
				puts_(cmd, w);
				sep = ",";
			}
		}
	}
	if (cmd->len > CMDLINE_MAX)
		fail("arguments too long for the kernel command line");

	/* linoxs-vm --kernel K word... (it passes the words to the kernel) */
	struct list vargv = { 0 };
	add(&vargv, vm);
	add(&vargv, "--kernel");
	add(&vargv, kernel);
	if (o->debug)
		fprintf(stderr, "linoxs: %s --kernel %s %s\n", vm, kernel, cmd->s);
	for (char *w = strtok(cmd->s, " "); w; w = strtok(NULL, " "))
		add(&vargv, w);
	add(&vargv, NULL);
	/* --attach: what is not attached is nothing to the program */
	for (int fd = 0; fd < 3 && o->attach && !keeper; fd++) {
		int null = (o->attach >> fd) & 1 ? -1 : open("/dev/null", fd ? O_WRONLY : O_RDONLY);
		if (null >= 0 && null != fd) {
			dup2(null, fd);
			close(null);
		}
	}
	execv(vm, (char *const *)vargv.v);
	fail("%s: %s", vm, strerror(errno));
}

/* Does a volume bring a directory of the default PATH? */
static int brings_programs(const struct list *vols)
{
	static const char *const path[] = { "/usr/local/sbin", "/usr/local/bin", "/usr/sbin",
		"/usr/bin", "/sbin", "/bin", "/usr", "/usr/local" };

	for (int i = 0; i < vols->n; i++) {
		const char *g = strchr(vols->v[i], ':');
		/* Only the Mac's directories: a new named volume is empty
		 * unless an image fills it. */
		if (g && !memchr(vols->v[i], '/', (size_t)(g - vols->v[i])))
			continue;
		for (size_t k = 0; g && k < sizeof(path) / sizeof(*path); k++) {
			size_t n = strlen(path[k]);
			if (!strncmp(g + 1, path[k], n) && (!g[1 + n] || g[1 + n] == ':'))
				return 1;
		}
	}
	return 0;
}

/*
 * The first word, W, when no --image or root is given: a program of this
 * Mac has a path that exists or looks like one (./x, /x); anything else is
 * an image, as in docker run. (An environment comes before both.)
 */
static int names_image(const struct opts *o, const char *w)
{
	if (o->root || o->image || o->disk || w[0] == '/' || !strncmp(w, "./", 2) ||
	    !strncmp(w, "../", 3))
		return 0;
	if (strchr(w, '/'))
		return access(w, F_OK) != 0;
	return !brings_programs(&o->vols);
}

void usage(void)
{
	fputs(usage_text, stdout);
}

/* linoxs env run: a program in an environment */
int env_run_cmd(int argc, char **argv)
{
	struct opts o = { 0 };
	int i = parse(&o, argc, argv);

	if (i >= argc)
		fail("usage: linoxs env run [OPTIONS] NAME [PROGRAM [ARGS...]]");
	const char *w = argv[i];
	if (o.name || o.detach || o.cidfile || o.health.n || o.size || o.image || o.root || o.disk)
		fail("--name, -d, --cidfile, --size, --image and health checks are not for env run");
	if (env_exists(w) && is_container(w))
		fail("%s is a container: linoxs exec %s PROGRAM", w, w);
	if (!env_exists(w))
		fail("no such environment: %s (see linoxs env ls)", w);
	return env_run(w, &o, i, argv, argc - i - 1, argv + i + 1);
}

static int run(int argc, char **argv)
{
	struct opts o = { 0 };
	struct list args = { 0 };
	int i = parse(&o, argc, argv);
	if (o.size)
		fail("--size is for linoxs create");
	/* After "--" it is a PROGRAM */
	if (i < argc && !(i && !strcmp(argv[i - 1], "--"))) {
		const char *w = argv[i];
		if (!o.root && !o.image && !o.disk && !strchr(w, '/') && env_exists(w) && !is_container(w))
			fail("%s is an environment: linoxs env run %s [PROGRAM...]; for the image of "
			     "that name, write %s:latest", w, w, w);
		if (names_image(&o, w)) {
			o.image = w;
			i++;
		}
	}
	if (o.systemd)
		fail("--init systemd is for environments: linoxs environment new NAME IMAGE --init systemd");
	if (o.mac_files)
		fail("--mac-files is for environments: linoxs environment new NAME IMAGE --mac-files; "
		     "for a container, -v the folders it needs");
	health_options_ok(&o);
	if ((o.name || o.detach || o.cidfile) && o.image)
		return container_run(&o, argc - i, argv + i);
	if (o.detach || o.cidfile)
		fail("%s is for images", o.detach ? "--detach" : "--cidfile");
	settle_options(&o);
	const char *root = o.root, *workdir = o.workdir, *user = o.user, *image = o.image, *disk = o.disk;
	int no_cwd = o.no_cwd;
	if (o.rm && !image)
		fail("--rm is for images");

	/*
	 * --image: linoxs-image gives us the image's directory, with its
	 * filesystem and config (decision 0007). As in docker run, the Mac's
	 * files are not visible except through -v, and PROGRAM is the image's.
	 */
	char *conf = root ? xasprintf("%s/.linoxs", root) : NULL;
	if (image) {
		if (root || disk)
			fail("--image cannot be used with --root or --disk");
		conf = image_dir(image, o.platform);
		image_platform(&o, conf);
		ports_of_image(&o, conf);
		no_cwd = 1;
	}

	/* The image's config, saved with the root (tools/m5/image-config.sh) */
	struct list img_ep = { 0 }, img_cmd = { 0 };
	char *img_workdir = NULL, *img_user = NULL;
	if (conf) {
		img_workdir = read_line(xasprintf("%s/workdir", conf));
		img_user = read_line(xasprintf("%s/user", conf));
		read_args(xasprintf("%s/entrypoint", conf), &img_ep);
		read_args(xasprintf("%s/cmd", conf), &img_cmd);
	}
	/* As docker run: --entrypoint replaces the image's entrypoint and
	 * drops its command; "" means none. */
	if (o.entrypoint) {
		img_ep.n = 0;
		img_cmd.n = 0;
		if (*o.entrypoint)
			add(&img_ep, o.entrypoint);
	}
	if (i >= argc && !img_ep.n && !img_cmd.n)
		fail("no program given (see linoxs run --help)");

	struct list vabs = { 0 };
	volumes(&o.vols, &vabs);

	char cwd[PATH_MAX];
	if (!getcwd(cwd, sizeof(cwd)))
		fail("getcwd: %s", strerror(errno));
	if (!no_cwd) {
		if (strchr(cwd, ':'))
			fail("current directory contains ':'; use --no-cwd and --volume");
		add(&vabs, xasprintf("%s:%s", cwd, cwd));
		if (!workdir && !img_workdir)
			workdir = cwd;
	}
	/* -w, else the image's WorkingDir, else the current directory */
	if (!workdir)
		workdir = img_workdir;
	if (!user)
		user = img_user;

	/*
	 * The command, as docker run builds it: the entrypoint, then our
	 * arguments, or the image's command if we gave none. When what runs
	 * is our own PROGRAM, a host path is made absolute and made visible.
	 */
	for (int k = 0; k < img_ep.n; k++)
		add(&args, img_ep.v[k]);
	if (i >= argc) {
		for (int k = 0; k < img_cmd.n; k++)
			add(&args, img_cmd.v[k]);
	} else {
		const char *prog = argv[i];
		if (!image && !img_ep.n && strchr(prog, '/')) {
			char *p = absolute(prog), *dir = strdup(p);
			struct stat st;
			if (stat(p, &st) || !S_ISREG(st.st_mode))
				fail("%s: not a regular file", prog);
			*strrchr(dir, '/') = 0;
			if (!*dir)
				strcpy(dir, "/");
			if (no_cwd || !under(p, cwd))
				add(&vabs, xasprintf("%s:%s:ro", dir, dir));
			prog = p;
		}
		add(&args, prog);
		for (int k = i + 1; k < argc; k++)
		add(&args, argv[k]);
	}

	/*
	 * The program's environment, later entries replacing earlier ones
	 * with the same name, as docker run does:
	 *   a default PATH (and TERM on a terminal; init sets HOME from the
 *     user's passwd entry unless one of these does);
	 *   the image's environment, written by linoxs-image, or for a
	 *     --root by tools/m5/image-config.sh (an image's
	 *     PATH often adds its own directories, e.g. /opt/java/openjdk/bin);
	 *   --env-file files, in order;
	 *   -e, in order.
	 */
	struct list envv = { 0 };
	env_set(&envv, "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "");
	if (getenv("TERM") && isatty(1))
		env_set(&envv, xasprintf("TERM=%s", getenv("TERM")), "");
	if (conf) {
		char *img = xasprintf("%s/env", conf);
		if (!access(img, F_OK))
			env_file(&envv, img);
	}
	for (int k = 0; k < o.env_files.n; k++)
		env_file(&envv, o.env_files.v[k]);
	for (int k = 0; k < o.env.n; k++)
		env_set(&envv, o.env.v[k], "--env");

	/* The kernel command line */
	struct buf cmd = { 0 };
	kernel_words(&cmd, o.mem ? o.mem : "512M", o.cpus, o.emulate);
	/*
	 * Terminals go through the console tty (con0, /dev/console: line
	 * editing, ^C, job control); anything else (pipes, files, /dev/null)
	 * through /dev/hostfdN, which keeps pipe semantics (EOF, SIGPIPE).
	 * con0 reads fd 0 if it is a terminal and writes to whichever of
	 * fds 1 and 2 is one.
	 */
	int tin = isatty(0), tout = isatty(1), terr = isatty(2);
	char con[64], stdio[16] = "";
	snprintf(con, sizeof(con), " con=null ssl=null con0=%s,%s",
		 tin ? "fd:0" : "null", tout ? "fd:1" : terr ? "fd:2" : "null");
	puts_(&cmd, con);
	for (int fd = 0; fd < 3; fd++) {
		if ((fd == 0 && tin) || (fd == 1 && tout) || (fd == 2 && terr))
			continue;
		snprintf(stdio + strlen(stdio), sizeof(stdio) - strlen(stdio),
			 "%s%d", *stdio ? "," : "", fd);
	}
	if (*stdio) {
		puts_(&cmd, " LINOXS_HOSTFD=");
		puts_(&cmd, stdio);
	}
	/* Quiet: the kernel's console is tty1, a null channel, so not even
	 * emergency messages ("reboot: Power down") reach the user's
	 * terminal; linoxs-vm says when the kernel panics. */
	puts_(&cmd, o.debug ? " LINOXS_DEBUG=1" : " quiet console=tty1");
	put_list(&cmd, "LINOXS_ARGV", &args);
	put_list(&cmd, "LINOXS_ENV", &envv);
	struct locks locks;	/* open until linoxs-vm, which we become, ends */
	attach_volumes(&vabs, &cmd, &locks);
	put_list(&cmd, "LINOXS_VOL", &vabs);
	net_check(&o);
	net_links(&o, &o.hosts);		/* --link */
	put_list(&cmd, "LINOXS_HOSTS", &o.hosts);
	if (o.mac_address)
		puts_(&cmd, xasprintf(" LINOXS_HWADDR=%s", o.mac_address));
	put_settings(&cmd, &o);
	net_start_words(NULL, &o, &cmd);	/* joins for this run only */
	if (o.hostname) {
		struct list h = { 0 };
		add(&h, o.hostname);
		put_list(&cmd, "LINOXS_NAME", &h);
	}
	if (root) {
		struct list r = { 0 };
		add(&r, absolute(root));
		put_list(&cmd, "LINOXS_ROOT", &r);
	}
	/* r: read-only; c: no lock, several guests may share it; d: plain
	 * data, not a UML copy-on-write file */
	if (image)
		puts_(&cmd, xasprintf(" ubd0rcd=%s/rootfs.ext4 LINOXS_ROOTDEV=/dev/ubda", conf));
	if (disk) {
		if (strpbrk(disk, " ,:"))
			fail("--disk %s: the path must not contain spaces, commas or colons", disk);
		puts_(&cmd, xasprintf(" ubd0d=%s", absolute(disk)));
	}
	if (user && *user) {
		struct list u = { 0 };
		add(&u, user);
		put_list(&cmd, "LINOXS_USER", &u);
	}
	if (workdir) {
		struct list w = { 0 };
		add(&w, workdir);
		put_list(&cmd, "LINOXS_CWD", &w);
	}
	boot(&cmd, &o, 0);
}

int main(int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "run"))
		return run(argc - 2, argv + 2);
	if (argc >= 3 && !strcmp(argv[2], "build") && (!strcmp(argv[1], "image") || !strcmp(argv[1], "buildx"))) {
		argv++;		/* docker image build, docker buildx build */
		argc--;
	}
	if (argc >= 2 && !strcmp(argv[1], "build"))	/* with a help of its own */
		return build_cmd(argc - 2, argv + 2);
	static const struct { const char *name; int (*f)(int, char **); } cmds[] = {
		{ "create", env_create }, { "environment", environment_cmd }, { "env", environment_cmd }, { "shell", env_shell }, { "gui", env_gui }, { "apps", env_apps }, { "ssh", env_ssh }, { "up", env_up }, { "autostart", autostart }, { "ls", env_ls },
		{ "copy", env_copy }, { "backup", env_backup }, { "restore", env_restore },
		{ "volume", volume_cmd }, { "network", network_cmd }, { "compose", compose_cmd }, { "system", system_cmd }, { "version", version }, { "info", info_cmd },
	};
	/* docker's long forms */
	if (argc >= 3 && !strcmp(argv[2], "inspect") && (!strcmp(argv[1], "container") ||
	    !strcmp(argv[1], "image") || !strcmp(argv[1], "volume"))) {
		inspect_type = argv[1];
		argv++;
		argc--;
	}
	if (argc >= 3 && !strcmp(argv[1], "container")) {
		argv++;
		argc--;
		if (!strcmp(argv[1], "ls") || !strcmp(argv[1], "list"))
			argv[1] = "ps";
		else if (!strcmp(argv[1], "run"))
			return run(argc - 2, argv + 2);
	} else if (argc >= 3 && !strcmp(argv[1], "image")) {
		argv++;
		argc--;
		if (!strcmp(argv[1], "ls") || !strcmp(argv[1], "list"))
			argv[1] = "images";
		else if (!strcmp(argv[1], "prune"))
			return fail_status = 1, image_prune(argc - 2, argv + 2);
		else if (!strcmp(argv[1], "rm"))
			argv[1] = "rmi";
	}
	if (argc >= 2 && !(argc >= 3 && (!strcmp(argv[2], "-h") || !strcmp(argv[2], "--help")))) {
		int st = docker_word(argc - 1, argv + 1);
		if (st >= 0)
			return st;
	}
	for (size_t i = 0; argc >= 2 && i < sizeof(cmds) / sizeof(*cmds); i++)
		if (!strcmp(argv[1], cmds[i].name)) {
			if (argc >= 3 && (!strcmp(argv[2], "-h") || !strcmp(argv[2], "--help")))
				break;
			return cmds[i].f(argc - 2, argv + 2);
		}
	if (argc >= 3 && (!strcmp(argv[2], "-h") || !strcmp(argv[2], "--help"))) {
		fputs(usage_text, stdout);
		return 0;
	}
	if (argc >= 2 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help") ||
			  !strcmp(argv[1], "help"))) {
		fputs(usage_text, stdout);
		return 0;
	}
	if (argc >= 2 && (!strcmp(argv[1], "load") || !strcmp(argv[1], "tag") || !strcmp(argv[1], "login") || !strcmp(argv[1], "logout") ||
			  !strcmp(argv[1], "save") || !strcmp(argv[1], "import") || !strcmp(argv[1], "push"))) {
		char *helper = xasprintf("%s/linoxs-image", exe_dir());
		argv[0] = helper;
		execv(helper, argv);
		fail("%s: %s", helper, strerror(errno));
	}
	if (argc >= 2 && !strcmp(argv[1], "desktop")) {	/* a shell script */
		char *helper = xasprintf("%s/linoxs-desktop", exe_dir());
		argv[1] = helper;
		argv[0] = "/bin/sh";
		execv("/bin/sh", argv);
		fail("%s: %s", helper, strerror(errno));
	}
	fputs(usage_text, stderr);
	return 2;
}

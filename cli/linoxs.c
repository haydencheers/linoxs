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
#include <arpa/inet.h>
#include <mach-o/dyld.h>
#include <netinet/in.h>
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
	"usage: linoxs run [OPTIONS] [--] PROGRAM [ARGS...]\n"
	"       linoxs run [OPTIONS] --image IMAGE [PROGRAM [ARGS...]]\n"
	"\n"
	"Environments: named Linux systems that keep their changes\n"
	"       linoxs create NAME --image IMAGE [--size SIZE] [OPTIONS]\n"
	"       linoxs run [OPTIONS] NAME [PROGRAM [ARGS...]]\n"
	"       linoxs shell NAME        a shell in it\n"
	"       linoxs ls                list them\n"
	"       linoxs start NAME        keep it running until linoxs stop\n"
	"       linoxs stop NAME...      end its programs and shut it down\n"
	"       linoxs rm NAME...        delete it and everything in it\n"
	"\n"
	"Images\n"
	"       linoxs pull IMAGE        fetch an image again\n"
	"       linoxs load FILE IMAGE   add an OCI image archive to the store\n"
	"       linoxs images            list the store (~/.linoxs, or LINOXS_HOME)\n"
	"       linoxs rmi IMAGE...      remove images from the store\n"
	"\n"
	"Run a Linux arm64 program or a container image under linoxs.\n"
	"\n"
	"An environment starts with the first program run in it and stops after\n"
	"the last; programs run at the same time share it. Options given to\n"
	"create are kept for every run. PROGRAM is a path in the environment and\n"
	"runs without the image's entrypoint (as docker exec).\n"
	"\n"
	"  -v, --volume HOST:GUEST[:ro]  make a host directory visible inside\n"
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
	"      --rm                      accepted with --image, which never keeps\n"
	"                                changes, for docker's sake\n"
	"      --image IMAGE             run a container image, e.g. alpine:3;\n"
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
	"  -p, --publish [ADDR:]HOST:GUEST[/tcp|/udp]\n"
	"                                forward port HOST on ADDR (default\n"
	"                                127.0.0.1; 0.0.0.0 = all interfaces)\n"
	"                                to port GUEST inside, as docker -p\n"
	"      --no-net                  no network (default: outbound access\n"
	"                                through a userspace NAT, linoxs-net)\n"
	"  -m, --mem SIZE                guest memory (default 512M; 2G for an\n"
	"                                environment)\n"
	"      --cpus N                  number of CPUs (default: as many as the\n"
	"                                Mac has performance cores)\n"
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

void fail(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("linoxs: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(125);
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
static char *find_file(const char *env, const char *rel)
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
char *image_dir(const char *image)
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
		exit(125);	/* it has said why */
	dir[strcspn(dir, "\n")] = 0;
	return dir;
}

int parse(struct opts *o, int argc, char **argv)
{
	int i;

	for (i = 0; i < argc; i++) {
		const char *a = argv[i];
#define VALUE() (i + 1 < argc ? argv[++i] : (fail("%s needs a value", a), ""))
		if (!strcmp(a, "--")) {
			i++;
			break;
		} else if (!strcmp(a, "-v") || !strcmp(a, "--volume")) {
			add(&o->vols, VALUE());
		} else if (!strcmp(a, "-e") || !strcmp(a, "--env")) {
			add(&o->env, VALUE());
		} else if (!strcmp(a, "--env-file")) {
			add(&o->env_files, VALUE());
		} else if (!strcmp(a, "-w") || !strcmp(a, "--workdir")) {
			o->workdir = VALUE();
		} else if (!strcmp(a, "-u") || !strcmp(a, "--user")) {
			o->user = VALUE();
		} else if (!strcmp(a, "--entrypoint")) {
			o->entrypoint = VALUE();
		} else if (!strcmp(a, "-p") || !strcmp(a, "--publish")) {
			add(&o->ports, VALUE());
		} else if (!strcmp(a, "--no-net")) {
			o->no_net = 1;
		} else if (!strcmp(a, "--no-cwd")) {
			o->no_cwd = 1;
		} else if (!strcmp(a, "--image")) {
			o->image = VALUE();
		} else if (!strcmp(a, "--disk")) {
			o->disk = VALUE();	/* linoxs-image: a writable /dev/ubda */
		} else if (!strcmp(a, "--root")) {
			o->root = VALUE();
		} else if (!strcmp(a, "-m") || !strcmp(a, "--mem")) {
			o->mem = VALUE();
		} else if (!strcmp(a, "--cpus")) {
			o->cpus = VALUE();
		} else if (!strcmp(a, "--size")) {
			o->size = VALUE();
		} else if (!strcmp(a, "--rm")) {
			o->rm = 1;
		} else if (!strcmp(a, "--debug")) {
			o->debug = 1;
		} else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			fputs(usage_text, stdout);
			exit(0);
		} else if (a[0] == '-') {
			fail("unknown option %s (see linoxs run --help)", a);
		} else {
			break;
		}
#undef VALUE
	}
	return i;
}

void volumes(const struct list *vols, struct list *out)
{
	for (int v = 0; v < vols->n; v++) {
		char *spec = strdup(vols->v[v]), *guest = strchr(spec, ':'), *opt;
		if (!guest || !guest[1])
			fail("--volume %s: want HOST:GUEST[:ro]", vols->v[v]);
		*guest++ = 0;
		opt = strchr(guest, ':');
		if (opt && strcmp(opt, ":ro") && strcmp(opt, ":rw"))
			fail("--volume %s: option must be ro or rw", vols->v[v]);
		if (guest[0] != '/')
			fail("--volume %s: guest path must be absolute", vols->v[v]);
		char *h = absolute(spec);
		if (strchr(h, ':'))
			fail("--volume %s: host path contains ':'", vols->v[v]);
		add(out, xasprintf("%s:%s", h, guest));
	}
}

/* --cpus N. Docker takes fractions too ("1.5"); CPUs here are whole. */
static int cpu_count(const char *s)
{
	int n = 0, cores = 0;
	size_t len = sizeof(n);
	char *end;

	if (s) {
		long v = strtol(s, &end, 10);

		if (!*s || *end || v < 1 || v > 32)
			fail("--cpus %s: want a whole number from 1 to 32", s);
		len = sizeof(cores);
		if (!sysctlbyname("hw.logicalcpu", &cores, &len, NULL, 0) && v > cores)
			fail("--cpus %s: this Mac has %d", s, cores);
		return (int)v;
	}
	if (sysctlbyname("hw.perflevel0.logicalcpu", &n, &len, NULL, 0) || n < 1)
		n = 1;
	return n;
}

void kernel_words(struct buf *cmd, const char *mem, const char *cpus)
{
	char *initrd = find_file("LINOXS_INITRD", "../guest/initramfs.cpio");

	if (strchr(initrd, ' '))
		fail("%s: the initramfs path must not contain spaces", initrd);
	puts_(cmd, "mem=");
	puts_(cmd, mem);
	puts_(cmd, xasprintf(" ncpus=%d", cpu_count(cpus)));
	/* With several CPUs, starting and stopping waits several times until each
	 * has passed a quiet point; ask them instead of waiting for their ticks
	 * (about 90 ms less for a short run). */
	puts_(cmd, " rcupdate.rcu_expedited=1");
	puts_(cmd, " initrd=");
	puts_(cmd, initrd);
}

/*
 * Largest packet between the guest and linoxs-net. It only travels through a
 * socket, so large ones save system calls and TCP processing: measured, 5
 * times the speed of 1500 out of the guest and 2 times into it. Not larger:
 * slirp's TCP window is 64 KiB and must hold two. The driver's receive
 * buffer is 32 KiB (os-linoxs/net.c).
 */
#define NET_MTU 32752
#define MAX_TCP_PORTS 64	/* as os-linoxs/hostport.c */

/*
 * A published TCP port: listen on the Mac, for the guest kernel to accept
 * from (os-linoxs/hostport.c), so that the data does not pass through the
 * NAT. SPEC is [ADDR:]HOST:GUEST[/tcp]. Returns the socket, with *guest set,
 * or -1 for a UDP port, which is the NAT's.
 */
static int listen_port(const char *spec, int *guest)
{
	struct sockaddr_in sa = { .sin_family = AF_INET };
	char *s = strdup(spec), *proto = strchr(s, '/'), *last, *e1, *e2;
	long hp, gp = 0;
	int fd, one = 1;

	if (proto) {
		*proto++ = 0;
		if (!strcmp(proto, "udp"))
			return -1;
		if (strcmp(proto, "tcp"))
			goto bad;
	}
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	/* ADDR: is present when there are two colons */
	if ((last = strrchr(s, ':')) && last != strchr(s, ':')) {
		*strchr(s, ':') = 0;
		if (inet_pton(AF_INET, s, &sa.sin_addr) != 1)
			goto bad;
		s += strlen(s) + 1;
	}
	hp = strtol(s, &e1, 10);
	if (e1 == s || *e1 != ':')
		goto bad;
	gp = strtol(e1 + 1, &e2, 10);
	if (e2 == e1 + 1 || *e2 || hp < 1 || hp > 65535 || gp < 1 || gp > 65535)
		goto bad;
	sa.sin_port = htons(hp);
	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		fail("socket: %s", strerror(errno));
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) || listen(fd, SOMAXCONN)) {
		char a[INET_ADDRSTRLEN];
		fail("cannot listen on %s:%ld/tcp: %s",
		     inet_ntop(AF_INET, &sa.sin_addr, a, sizeof(a)), hp,
		     strerror(errno));
	}
	fcntl(fd, F_SETFD, FD_CLOEXEC);		/* not for the helper */
	*guest = gp;
	return fd;
bad:
	fail("bad -p %s (want [ADDR:]HOST:GUEST[/tcp|/udp], IPv4, no ranges)", spec);
	return -1;
}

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
			int *tcp = calloc(o->ports.n + 1, sizeof(*tcp));
			int *guest = calloc(o->ports.n + 1, sizeof(*guest));
			for (int k = 0; k < o->ports.n; k++) {
				tcp[k] = listen_port(o->ports.v[k], &guest[k]);
				if (tcp[k] >= 0 && ++ntcp > MAX_TCP_PORTS)
					fail("more than %d published TCP ports", MAX_TCP_PORTS);
			}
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
				for (int k = 0; k < o->ports.n; k++) {
					if (tcp[k] >= 0)
						continue;
					add(&h, "-p");
					add(&h, o->ports.v[k]);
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
			for (int k = 0; k < o->ports.n; k++) {
				if (tcp[k] < 0)
					continue;
				fcntl(tcp[k], F_SETFD, 0);
				snprintf(w, sizeof(w), "%s%d:%d", sep, tcp[k], guest[k]);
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
	execv(vm, (char *const *)vargv.v);
	fail("%s: %s", vm, strerror(errno));
}

/* Does W name an environment, where a PROGRAM could stand? */
static int names_env(const struct opts *o, const char *w)
{
	if (o->root || o->image || o->disk || strchr(w, '/'))
		return 0;
	if (env_exists(w))
		return 1;
	/* Without a root there is no PATH to find a bare name in, unless
	 * volumes bring one. */
	if (!o->vols.n)
		fail("no environment called %s (see linoxs ls); a program of this Mac's "
		     "is given with its path, e.g. ./%s", w, w);
	return 0;
}

static int run(int argc, char **argv)
{
	struct opts o = { 0 };
	struct list args = { 0 };
	int i = parse(&o, argc, argv);
	const char *root = o.root, *workdir = o.workdir, *user = o.user, *image = o.image, *disk = o.disk;
	int no_cwd = o.no_cwd;

	if (o.size)
		fail("--size is for linoxs create");
	/* After "--" it is a PROGRAM */
	if (i < argc && !(i && !strcmp(argv[i - 1], "--")) && names_env(&o, argv[i]))
		return env_run(argv[i], &o, i, argv, argc - i - 1, argv + i + 1);
	if (o.rm && !image)
		fail("--rm is for --image");

	/*
	 * --image: linoxs-image gives us the image's directory, with its
	 * filesystem and config (decision 0007). As in docker run, the Mac's
	 * files are not visible except through -v, and PROGRAM is the image's.
	 */
	char *conf = root ? xasprintf("%s/.linoxs", root) : NULL;
	if (image) {
		if (root || disk)
			fail("--image cannot be used with --root or --disk");
		conf = image_dir(image);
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
	kernel_words(&cmd, o.mem ? o.mem : "512M", o.cpus);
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
	put_list(&cmd, "LINOXS_VOL", &vabs);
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
	static const struct { const char *name; int (*f)(int, char **); } cmds[] = {
		{ "create", env_create }, { "shell", env_shell }, { "start", env_start },
		{ "stop", env_stop }, { "ls", env_ls }, { "rm", env_rm },
	};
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
	if (argc >= 2 && (!strcmp(argv[1], "pull") || !strcmp(argv[1], "load") ||
			  !strcmp(argv[1], "images") || !strcmp(argv[1], "rmi"))) {
		char *helper = xasprintf("%s/linoxs-image", exe_dir());
		if (!strcmp(argv[1], "images"))
			argv[1] = "list";
		else if (!strcmp(argv[1], "rmi"))
			argv[1] = "rm";
		argv[0] = helper;
		execv(helper, argv);
		fail("%s: %s", helper, strerror(errno));
	}
	fputs(usage_text, stderr);
	return 2;
}

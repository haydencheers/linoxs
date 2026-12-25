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
 *   LINOXS_VOL   host directories: HOST:GUEST[:ro], one file:
 *                HOST:GUEST:[ro,]file, memory: tmpfs:GUEST[:OPTIONS],
 *                named volumes: @DEVICE:GUEST[:ro][,nocopy]
 *   LINOXS_HOSTS lines for /etc/hosts: NAME:ADDRESS (or host-gateway)
 *   LINOXS_ROOT  host directory to use as / (overlaid on tmpfs, so writes
 *                stay in the guest); none: an empty tmpfs root
 *   LINOXS_ROOTDEV block device with an ext4 filesystem to use as / the
 *                same way (a container image, decision 0007)
 *   LINOXS_CWD   working directory inside
 *   LINOXS_HWADDR eth0's hardware address (--mac-address)
 *   LINOXS_MAC   the Mac's home folder: it, and /Volumes, at their own paths
 *                (--mac-files, decision 0024)
 *   LINOXS_USER  USER[:GROUP] to run the program as, names or ids, looked
 *                up in the root's /etc/passwd and /etc/group (default: 0)
 *   LINOXS_HOSTFD which of fds 0-2 are /dev/hostfdN (the host's own fd,
 *                with pipe semantics) rather than the console tty (tty0)
 *   LINOXS_NET   1: configure eth0 for the userspace NAT (linoxs-net, which
 *                uses the slirp addresses: guest 10.0.2.15/24, gateway
 *                10.0.2.2, DNS 10.0.2.3)
 *   LINOXS_DEBUG 1: say what init does, on stderr
 *   LINOXS_ARCH  amd64: x86-64 programs run under QEMU's user mode, from the
 *                second archive of initramfs-amd64.cpio (decision 0022)
 *
 * An environment (decision 0008) has no LINOXS_ARGV, ENV, USER or CWD, but:
 *
 *   LINOXS_SESSIONS 1: take programs to run from fds 0 and 1 (sessions.c)
 *   LINOXS_ROOTRW   1: LINOXS_ROOTDEV is / itself, and keeps its changes
 *   LINOXS_NAME     the host name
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
#include <grp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <termios.h>

#include "init.h"

static int debug;
static volatile pid_t child;

void say(const char *fmt, ...)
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

void finish(int status)
{
	char buf[16];
	int fd;

	/* On a terminal our messages go through the console tty: let it
	 * drain to the host before powering off, or they are lost. */
	fflush(NULL);
	for (fd = 0; fd <= 2; fd++)
		if (isatty(fd))
			tcdrain(fd);
	volumes_down();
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

void die(const char *fmt, ...)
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
char **decode_list(const char *s)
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

/*
 * Where PATH is under /newroot, with the links on the way followed as the
 * program will see them: /var/run/x is /newroot/run/x, not our own /run/x.
 * What does not exist is taken as it is written.
 */
static void in_root(const char *path, char *out, size_t size)
{
	char todo[8192], link[4096], next[4096];
	int hops = 0;

	snprintf(todo, sizeof(todo), "%s", path);
	snprintf(out, size, "/newroot");
	for (char *p = todo; *p;) {
		char *e;
		ssize_t n;

		while (*p == '/')
			p++;
		e = p + strcspn(p, "/");
		if (e == p)
			break;
		if (e - p == 1 && *p == '.') {
			p = e;
			continue;
		}
		if (e - p == 2 && !strncmp(p, "..", 2)) {
			if (strcmp(out, "/newroot"))
				*strrchr(out, '/') = 0;
			p = e;
			continue;
		}
		if (snprintf(next, sizeof(next), "%s/%.*s", out, (int)(e - p), p) >= (int)sizeof(next))
			die("%s: too long", path);
		n = readlink(next, link, sizeof(link) - 1);
		if (n < 0) {
			snprintf(out, size, "%s", next);
			p = e;
			continue;
		}
		link[n] = 0;
		if (++hops > 40)
			die("%s: too many links", path);
		if (link[0] == '/')
			snprintf(out, size, "/newroot");
		char *rest = strdup(e);
		if (snprintf(todo, sizeof(todo), "%s/%s", link, rest) >= (int)sizeof(todo))
			die("%s: too long", path);
		free(rest);
		p = todo;
	}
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

void must_mount(const char *src, const char *dst, const char *type,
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

/* 1 if path is an ELF file with a PT_LOAD the kernel cannot map at this
 * page size (p_vaddr and p_offset disagree modulo the page size): built
 * for smaller pages. The kernel refuses it with ENOEXEC (fs/binfmt_elf.c,
 * linoxs check); this lets us say why. */
static int elf_misaligned(const char *path)
{
	unsigned char eh[64], ph[56];
	long page = sysconf(_SC_PAGESIZE);
	int fd = open(path, O_RDONLY | O_CLOEXEC), bad = 0;

	if (fd < 0)
		return 0;
	if (pread(fd, eh, sizeof(eh), 0) == sizeof(eh) && !memcmp(eh, "\177ELF", 4) &&
	    eh[4] == 2) {
		unsigned long long phoff = *(unsigned long long *)(eh + 32);
		unsigned phentsize = *(unsigned short *)(eh + 54), phnum = *(unsigned short *)(eh + 56);
		for (unsigned i = 0; i < phnum && !bad; i++) {
			if (pread(fd, ph, sizeof(ph), (off_t)(phoff + (unsigned long long)i * phentsize)) != sizeof(ph))
				break;
			if (*(unsigned *)ph == 1) {	/* PT_LOAD */
				unsigned long long off = *(unsigned long long *)(ph + 8);
				unsigned long long va = *(unsigned long long *)(ph + 16);
				bad = ((va - off) & (unsigned long long)(page - 1)) != 0;
			}
		}
	}
	close(fd);
	return bad;
}

/*
 * Who the program runs as. Resolved by hand from the root's files: this
 * is a static binary, and glibc's getpwnam would want the root's NSS
 * modules.
 */
struct ident {
	uid_t uid;
	gid_t gid;
	gid_t groups[64];
	int ngroups;
	char name[64], home[256];
};

static int number(const char *s, unsigned *out)
{
	char *end;
	unsigned long v;

	if (*s < '0' || *s > '9')
		return 0;
	v = strtoul(s, &end, 10);
	*out = (unsigned)v;
	return !*end && v < 0xffffffffUL;
}

/* Split a passwd/group line in place; returns the number of fields. */
static int fields(char *line, char **f, int max)
{
	int n = 0;

	memset(f, 0, max * sizeof(*f));
	line[strcspn(line, "\n")] = 0;
	while (n < max && line) {
		f[n++] = line;
		line = strchr(line, ':');
		if (line)
			*line++ = 0;
	}
	return n;
}

/* 0, or an error message. SPEC is USER[:GROUP]; empty means root. */
static const char *resolve_user(const char *spec, struct ident *id)
{
	static char err[160];
	char user[128], *group, line[1024], *f[8];
	unsigned n;
	int by_id, found = 0;
	FILE *p;

	snprintf(user, sizeof(user), "%s", spec && *spec ? spec : "0");
	group = strchr(user, ':');
	if (group)
		*group++ = 0;
	if (!*user)
		strcpy(user, "0");
	by_id = number(user, &n);
	id->uid = by_id ? n : 0;
	id->gid = 0;
	snprintf(id->home, sizeof(id->home), "%s", by_id && n == 0 ? "/root" : "/");
	id->name[0] = 0;

	p = fopen("/etc/passwd", "r");
	while (p && !found && fgets(line, sizeof(line), p)) {
		unsigned uid, gid;
		if (fields(line, f, 7) < 6 || !number(f[2], &uid) || !number(f[3], &gid))
			continue;
		if (by_id ? uid != id->uid : strcmp(f[0], user) != 0)
			continue;
		found = 1;
		id->uid = uid;
		id->gid = gid;
		snprintf(id->name, sizeof(id->name), "%s", f[0]);
		if (*f[5])
			snprintf(id->home, sizeof(id->home), "%s", f[5]);
	}
	if (p)
		fclose(p);
	if (!found && !by_id) {
		snprintf(err, sizeof(err), "unable to find user %s: no matching "
			 "entry in the guest's /etc/passwd", user);
		return err;
	}

	int gfound = !group || number(group, &n);
	if (group && gfound)
		id->gid = n;
	p = fopen("/etc/group", "r");
	while (p && fgets(line, sizeof(line), p)) {
		unsigned gid;
		if (fields(line, f, 4) < 3 || !number(f[2], &gid))
			continue;
		if (!gfound && !strcmp(f[0], group)) {
			id->gid = gid;
			gfound = 1;
		}
		/* supplementary: the groups that list the user, unless a
		 * group was asked for (then only that one, as docker) */
		if (group || !id->name[0])
			continue;
		char *m = f[3] ? f[3] : "";
		for (char *t = strtok(m, ","); t; t = strtok(NULL, ","))
			if (!strcmp(t, id->name) && id->ngroups < 63)
				id->groups[id->ngroups++] = gid;
	}
	if (p)
		fclose(p);
	if (!gfound) {
		snprintf(err, sizeof(err), "unable to find group %s: no matching "
			 "entry in the guest's /etc/group", group);
		return err;
	}
	id->groups[id->ngroups++] = id->gid;
	return NULL;
}

/* ENV with HOME=HOME added if it has no HOME. */
static char **with_home(char **env, const char *home)
{
	int n = 0;

	for (char **v = env; *v; v++, n++)
		if (!strncmp(*v, "HOME=", 5))
			return env;
	char **out = calloc(n + 2, sizeof(*out));
	memcpy(out, env, n * sizeof(*out));
	asprintf(&out[n], "HOME=%s", home);
	return out;
}

/* The path exec_prog last tried, for error messages. */
static char exec_path[4096];

/* execve with a PATH search, like execvpe, except that an ELF file that
 * fails with ENOEXEC is reported, not run as a shell script (execvpe's
 * fallback would feed the binary to /bin/sh). Scripts without #! still
 * run with /bin/sh. Returns only on failure, with errno set. */
/* A macOS (Mach-O) program: thin 32/64-bit, either byte order, or a
 * universal ("fat") binary. Java class files share the fat magic; a fat
 * header's architecture count is small, a class file's version is not. */
static int is_macho(const unsigned char *m)
{
	static const unsigned char thin[][4] = {
		{ 0xcf, 0xfa, 0xed, 0xfe }, { 0xce, 0xfa, 0xed, 0xfe },
		{ 0xfe, 0xed, 0xfa, 0xcf }, { 0xfe, 0xed, 0xfa, 0xce },
	};
	for (unsigned i = 0; i < sizeof(thin) / sizeof(thin[0]); i++)
		if (!memcmp(m, thin[i], 4))
			return 1;
	if (m[0] == 0xca && m[1] == 0xfe && m[2] == 0xba && (m[3] == 0xbe || m[3] == 0xbf)) {
		unsigned n = (unsigned)m[4] << 24 | m[5] << 16 | m[6] << 8 | m[7];
		return n > 0 && n < 32;
	}
	return 0;
}

static int is_macho_file(const char *path)
{
	unsigned char m[8];
	int fd = open(path, O_RDONLY | O_CLOEXEC), ok;

	if (fd < 0)
		return 0;
	ok = read(fd, m, sizeof(m)) == sizeof(m) && is_macho(m);
	close(fd);
	return ok;
}

static void exec_one(const char *path, char **argv, char **env)
{
	snprintf(exec_path, sizeof(exec_path), "%s", path);
	execve(path, argv, env);
	if (errno == ENOEXEC) {
		unsigned char magic[8] = { 0 };
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		int got = fd >= 0 ? (int)read(fd, magic, sizeof(magic)) : 0;
		int elf = got >= 4 && !memcmp(magic, "\177ELF", 4);
		if (fd >= 0)
			close(fd);
		/* not a script either: report it rather than feed it to sh */
		if (!elf && got == 8 && is_macho(magic))
			elf = 1;
		if (!elf) {
			int n = 0;
			while (argv[n])
				n++;
			char **sv = calloc(n + 2, sizeof(*sv));
			sv[0] = "/bin/sh";
			sv[1] = (char *)path;
			for (int i = 1; i <= n; i++)
				sv[i + 1] = argv[i];
			execve("/bin/sh", sv, env);
		}
		errno = ENOEXEC;
	}
}

static void exec_prog(char **argv, char **env)
{
	const char *path = NULL;
	int eacces = 0;

	if (strchr(argv[0], '/')) {
		exec_one(argv[0], argv, env);
		return;
	}
	for (char **e = env; *e; e++)
		if (!strncmp(*e, "PATH=", 5))
			path = *e + 5;
	if (!path)
		path = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
	for (const char *p = path;; ) {
		const char *c = strchr(p, ':');
		size_t n = c ? (size_t)(c - p) : strlen(p);
		char buf[4096];
		snprintf(buf, sizeof(buf), "%.*s%s%s", (int)n, p, n ? "/" : "", argv[0]);
		exec_one(buf, argv, env);
		if (errno == EACCES)
			eacces = 1;
		else if (errno != ENOENT && errno != ENOTDIR)
			return;		/* found but failed: report this one */
		if (!c)
			break;
		p = c + 1;
	}
	snprintf(exec_path, sizeof(exec_path), "%s", argv[0]);
	errno = eacces ? EACCES : ENOENT;
}

/* The ELF interpreter (PT_INTERP) a program asks for, if any. */
static int elf_interp(const char *path, char *out, size_t len)
{
	unsigned char eh[64], ph[56];
	int fd = open(path, O_RDONLY | O_CLOEXEC), ok = 0;

	if (fd < 0)
		return 0;
	if (pread(fd, eh, sizeof(eh), 0) == sizeof(eh) && !memcmp(eh, "\177ELF", 4) &&
	    eh[4] == 2) {	/* 64-bit, little-endian assumed (arm64) */
		unsigned long long phoff = *(unsigned long long *)(eh + 32);
		unsigned phentsize = *(unsigned short *)(eh + 54), phnum = *(unsigned short *)(eh + 56);
		for (unsigned i = 0; i < phnum && !ok; i++) {
			if (pread(fd, ph, sizeof(ph), (off_t)(phoff + (unsigned long long)i * phentsize)) != sizeof(ph))
				break;
			if (*(unsigned *)ph == 3) {	/* PT_INTERP */
				unsigned long long off = *(unsigned long long *)(ph + 8);
				unsigned long long sz = *(unsigned long long *)(ph + 32);
				if (sz && sz < len && pread(fd, out, sz, (off_t)off) == (ssize_t)sz) {
					out[sz] = 0;
					ok = 1;
				}
			}
		}
	}
	close(fd);
	return ok;
}

/* The loopback interface up (its 127.0.0.1 comes with it). */
static void loopback_up(void)
{
	struct ifreq ifr = { 0 };
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (s < 0)
		return;
	strcpy(ifr.ifr_name, "lo");
	if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
		if (ioctl(s, SIOCSIFFLAGS, &ifr))
			say("lo up: %s", strerror(errno));
	}
	close(s);
}

static void set_addr(struct sockaddr *sa, const char *ip)
{
	struct sockaddr_in *in = (struct sockaddr_in *)sa;

	memset(in, 0, sizeof(*in));
	in->sin_family = AF_INET;
	inet_pton(AF_INET, ip, &in->sin_addr);
}

/* eth0: 10.0.2.15/24, default route via 10.0.2.2 */
static void network_up(void)
{
	struct ifreq ifr = { 0 };
	struct rtentry rt = { 0 };
	int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (s < 0)
		return;
	strcpy(ifr.ifr_name, "eth0");
	const char *hw = getenv("LINOXS_HWADDR");	/* before it is up */
	unsigned m[6];
	if (hw && sscanf(hw, "%2x:%2x:%2x:%2x:%2x:%2x", m, m + 1, m + 2, m + 3, m + 4, m + 5) == 6) {
		ifr.ifr_hwaddr.sa_family = ARPHRD_ETHER;
		for (int i = 0; i < 6; i++)
			ifr.ifr_hwaddr.sa_data[i] = (char)m[i];
		if (ioctl(s, SIOCSIFHWADDR, &ifr))
			say("eth0 hardware address %s: %s", hw, strerror(errno));
		memset(&ifr.ifr_hwaddr, 0, sizeof(ifr.ifr_hwaddr));
	}
	set_addr(&ifr.ifr_addr, "10.0.2.15");
	if (ioctl(s, SIOCSIFADDR, &ifr))
		say("eth0 address: %s", strerror(errno));
	set_addr(&ifr.ifr_netmask, "255.255.255.0");
	if (ioctl(s, SIOCSIFNETMASK, &ifr))
		say("eth0 netmask: %s", strerror(errno));
	if (ioctl(s, SIOCGIFFLAGS, &ifr) == 0) {
		ifr.ifr_flags |= IFF_UP | IFF_RUNNING;
		if (ioctl(s, SIOCSIFFLAGS, &ifr))
			say("eth0 up: %s", strerror(errno));
	}
	/* User-defined networks (cli/network.c): their addresses, eth0:1 on */
	const char *nets = getenv("LINOXS_NETS");
	char list[512];
	snprintf(list, sizeof(list), "%s", nets ? nets : "");
	int k = 1;
	for (char *p = list, *a; (a = strsep(&p, ",")); k++) {
		if (!*a)
			continue;
		struct ifreq al = { 0 };
		snprintf(al.ifr_name, sizeof(al.ifr_name), "eth0:%d", k);
		set_addr(&al.ifr_addr, a);
		if (ioctl(s, SIOCSIFADDR, &al))
			say("%s address %s: %s", al.ifr_name, a, strerror(errno));
		set_addr(&al.ifr_netmask, "255.255.255.0");
		if (ioctl(s, SIOCSIFNETMASK, &al))
			say("%s netmask: %s", al.ifr_name, strerror(errno));
		if (ioctl(s, SIOCGIFFLAGS, &al) == 0) {
			al.ifr_flags |= IFF_UP | IFF_RUNNING;
			ioctl(s, SIOCSIFFLAGS, &al);
		}
	}
	set_addr(&rt.rt_dst, "0.0.0.0");
	set_addr(&rt.rt_genmask, "0.0.0.0");
	set_addr(&rt.rt_gateway, "10.0.2.2");
	rt.rt_flags = RTF_UP | RTF_GATEWAY;
	if (ioctl(s, SIOCADDRT, &rt))
		say("default route: %s", strerror(errno));
	close(s);
}

/* Name service files in the new root, unless the root brings its own
 * hosts file; resolv.conf always points at the NAT's DNS. */
static void write_file(const char *path, const char *text, int replace)
{
	int fd;

	if (!replace && access(path, F_OK) == 0)
		return;
	unlink(path);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) {
		say("%s: %s", path, strerror(errno));
		return;
	}
	write(fd, text, strlen(text));
	close(fd);
}

/* Give /etc/hosts a line for NAME, unless it has one; another for ADDR2. */
static void host_line(const char *addr, const char *addr2, const char *name, const char *mark)
{
	static const char path[] = "/newroot/etc/hosts";
	char line[1024], last = '\n';
	FILE *f = fopen(path, "re");

	while (f && fgets(line, sizeof(line), f)) {
		last = line[strlen(line) - 1];
		line[strcspn(line, "#\n")] = 0;
		strtok(line, " \t");
		for (char *w; (w = strtok(NULL, " \t")); )
			if (!strcmp(w, name)) {
				fclose(f);
				return;
			}
	}
	if (f)
		fclose(f);
	f = fopen(path, "ae");
	if (!f) {
		say("%s: %s", path, strerror(errno));
		return;
	}
	fprintf(f, "%s%s\t%s%s\n", last == '\n' ? "" : "\n", addr, name, mark);
	if (addr2)
		fprintf(f, "%s\t%s\n", addr2, name);
	fclose(f);
}

#define OWN_NAME "\t# this system, by linoxs"

/* Its own name: sudo, Java and others look it up. A copy or a renamed
 * environment has a line with the old one, which goes. */
static void own_name(const char *addr, const char *name)
{
	static const char path[] = "/newroot/etc/hosts", next[] = "/newroot/etc/.hosts.linoxs";
	char line[1024], want[300], *keep = NULL;
	size_t len = 0;
	int old = 0, there = 0;
	FILE *f = fopen(path, "re"), *k = open_memstream(&keep, &len);

	snprintf(want, sizeof(want), "%s\t%s%s\n", addr, name, OWN_NAME);
	while (f && k && fgets(line, sizeof(line), f)) {
		if (!strcmp(line, want))
			there = 1;
		else if (strstr(line, OWN_NAME "\n")) {
			old = 1;
			continue;
		}
		fputs(line, k);
	}
	if (f)
		fclose(f);
	if (!k || fclose(k))
		return;
	if (old && (f = fopen(next, "we"))) {	/* on a full disk the old one stays */
		int bad = fwrite(keep, 1, len, f) != len;
		if (fclose(f) || bad || rename(next, path))
			unlink(next);
	}
	free(keep);
	if (!there)
		host_line(addr, NULL, name, OWN_NAME);	/* not if the owner has one */
}

/* /etc/hosts: --add-host's lines, and what a program may expect. */
static void hosts_file(void)
{
	const char *net = getenv("LINOXS_NET");

	for (char **h = decode_list(getenv("LINOXS_HOSTS")); *h; h++) {
		char *addr = strpbrk(*h, ":=");

		*addr++ = 0;
		host_line(strcmp(addr, "host-gateway") ? addr : "10.0.2.2", NULL, *h, "");
	}
	host_line("127.0.0.1", "::1", "localhost", "");
	if (net && !strcmp(net, "1"))
		host_line("10.0.2.2", NULL, "host.linoxs.internal", "");

	char *name = decode_list(getenv("LINOXS_NAME"))[0];
	own_name(net && !strcmp(net, "1") ? "10.0.2.15" : "127.0.1.1", name && *name ? name : "linoxs");
}

/* tmpfs:GUEST[:OPTIONS], with mount(8)'s options as docker's --tmpfs has */
static void add_tmpfs(char *guest)
{
	static const struct { const char *name; unsigned long flag; } words[] = {
		{ "ro", MS_RDONLY }, { "nosuid", MS_NOSUID }, { "nodev", MS_NODEV },
		{ "noexec", MS_NOEXEC }, { "noatime", MS_NOATIME },
		{ "rw", 0 }, { "suid", 0 }, { "dev", 0 }, { "exec", 0 },
	};
	char *opt = strchr(guest, ':'), *w, dst[4096], data[1024] = "mode=1777";
	unsigned long flags = 0;

	if (opt)
		*opt++ = 0;
	while ((w = strsep(&opt, ","))) {
		size_t i, n = strlen(data);

		for (i = 0; i < sizeof(words) / sizeof(*words); i++)
			if (!strcmp(w, words[i].name))
				break;
		if (i < sizeof(words) / sizeof(*words))
			flags |= words[i].flag;
		else if (*w)
			snprintf(data + n, sizeof(data) - n, ",%s", w);
	}
	in_root(guest, dst, sizeof(dst));
	mkdirs(dst, 0755);
	must_mount("tmpfs", dst, "tmpfs", flags, data);
}

/* HOST:GUEST[:ro], HOST:GUEST:[ro,]file, tmpfs:GUEST[:OPTIONS], or
 * @DEVICE:GUEST[:ro][,nocopy] */
static void add_volume(const char *all, int number)
{
	char *spec = strdup(all), *guest = strchr(spec, ':'), *opt, *w;
	unsigned long flags = 0;
	char dst[4096], dir[64], src[4096];
	int file = 0, nocopy = 0, fd;

	if (!guest)
		die("bad volume %s (want HOST:GUEST[:ro])", all);
	*guest++ = 0;
	if (!strcmp(spec, "tmpfs")) {
		add_tmpfs(guest);
		return;
	}
	opt = strchr(guest, ':');
	if (opt)
		*opt++ = 0;
	while ((w = strsep(&opt, ","))) {
		if (!strcmp(w, "ro"))
			flags |= MS_RDONLY;
		else if (!strcmp(w, "file"))
			file = 1;
		else if (!strcmp(w, "nocopy"))
			nocopy = 1;
		else if (strcmp(w, "rw"))
			die("bad volume option %s", w);
	}
	in_root(guest, dst, sizeof(dst));
	if (!file) {
		mkdirs(dst, 0755);
		if (*spec == '@') {
			mount_volume(spec + 1, dst, flags != 0, nocopy);
			return;
		}
		must_mount("none", dst, "hostfs", flags, spec);
		return;
	}
	/*
	 * One file: hostfs shows directories, so mount the one it is in out
	 * of the program's sight, and the file from there in its place.
	 */
	char *base = strrchr(spec, '/');
	snprintf(src, sizeof(src), "/files/%d%s", number, base);
	*base = 0;
	snprintf(dir, sizeof(dir), "/files/%d", number);
	mkdirs(dir, 0700);
	must_mount("none", dir, "hostfs", flags, *spec ? spec : "/");
	w = strrchr(dst, '/');
	*w = 0;
	mkdirs(dst, 0755);
	*w = '/';
	fd = open(dst, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
	if (fd >= 0)
		close(fd);
	must_mount(src, dst, NULL, MS_BIND, NULL);
}

static void forward(int sig)
{
	if (child > 0)
		kill(child, sig);
}

int report_fd = -1;		/* sessions.c: say here if the program cannot run */

static void give_up(int status) __attribute__((noreturn));
static void give_up(int status)
{
	if (report_fd >= 0)
		(void)!write(report_fd, &(char){ (char)status }, 1);
	_exit(status);
}

/* Would exec_prog find PROG? */
int in_path(const char *prog, char **env)
{
	const char *p = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
	char buf[4096];

	if (strchr(prog, '/'))
		return !access(prog, X_OK);
	for (char **e = env; *e; e++)
		if (!strncmp(*e, "PATH=", 5))
			p = *e + 5;
	for (; p; p = strchr(p, ':') ? strchr(p, ':') + 1 : NULL) {
		int n = (int)strcspn(p, ":");
		snprintf(buf, sizeof(buf), "%.*s%s%s", n, p, n ? "/" : "", prog);
		if (!access(buf, X_OK))
			return 1;
	}
	return 0;
}

/*
 * --mac-files: the Mac's home folder and its drives at the paths they have
 * there, so a path is the same on both sides (decision 0024). linoxs-vm
 * shows of /Volumes only the drives the Finder shows. Not fatal: the
 * environment is still of use without them.
 */
static void mac_files(const char *home)
{
	const char *const at[] = { home, "/Volumes" };
	char dst[4096];

	for (int i = 0; i < 2; i++) {
		if (*at[i] != '/' || !strcmp(at[i], "/"))
			continue;
		in_root(at[i], dst, sizeof(dst));
		mkdirs(dst, 0755);
		if (mount("none", dst, "hostfs", MS_NOSUID | MS_NODEV, at[i]))
			say("the Mac's %s: %s", at[i], strerror(errno));
	}
	/* ~/Mac for root too: desktops made before decision 0008's person run
	 * as root. Only if nothing of that name is there. */
	struct stat st;
	if (!stat("/newroot/root", &st) && S_ISDIR(st.st_mode) && lstat("/newroot/root/Mac", &st))
		(void)!symlink(home, "/newroot/root/Mac");
}

void become(char **argv, char **env, const char *user, const char *cwd)
{
	static struct ident id;
	struct sigaction dfl = { 0 };
	const char *uerr;

	dfl.sa_handler = SIG_DFL;
	for (int s = 1; s < 32; s++)
		sigaction(s, &dfl, NULL);
	setsid();
	sigset_t none;
	sigemptyset(&none);
	sigprocmask(SIG_SETMASK, &none, NULL);
	if (isatty(0))
		ioctl(0, TIOCSCTTY, 1);
	if (serve_own)
		own_program(argv);
	uerr = resolve_user(user, &id);
	if (uerr) {
		fprintf(stderr, "linoxs: %s\n", uerr);
		if (isatty(2))
			tcdrain(2);
		give_up(126);
	}
	env = with_home(env, id.home);
	if (login_hold >= 0)
		env = login(env, id.uid, serve_windows ? "wayland" : NULL);
	if (cwd && chdir(*cwd ? cwd : id.home)) {
		if (*cwd)
			fprintf(stderr, "linoxs: %s: %s; starting in /\n", cwd, strerror(errno));
		chdir("/");
	}
	/* so that the user can reopen them (/dev/stdout, /dev/tty) */
	for (int fd = 0; id.uid && fd <= 2; fd++)
		fchown(fd, id.uid, -1);
	uerr = program_settings(id.groups, &id.ngroups, 64);
	if (uerr) {
		fprintf(stderr, "linoxs: %s\n", uerr);
		if (isatty(2))
			tcdrain(2);
		give_up(126);
	}
	if (setgroups(id.ngroups, id.groups) || setgid(id.gid) ||
	    setuid(id.uid)) {
		fprintf(stderr, "linoxs: user %d:%d: %s\n", id.uid, id.gid,
			strerror(errno));
		give_up(126);
	}
	if (serve_apps)
		list_apps(env);
	if (serve_windows) {
		/* Desktop programs talk to each other over D-Bus, and wait for
		 * it if it is not there. Without a PROGRAM to run, its own
		 * error is the better one. */
		env = start_windows(env, &argv, in_path(argv[0], env));
	}
	say("exec %s as %d:%d", argv[0], id.uid, id.gid);
	exec_prog(argv, env);
	/* Report from here: we hold the terminal. Once this session
	 * leader exits the kernel hangs the tty up, so pid 1 could no
	 * longer write to it. */
	int e = errno;
	const char *prog = exec_path[0] ? exec_path : argv[0];
	char interp[256];
	if (e == ENOENT && elf_interp(prog, interp, sizeof(interp)) &&
	    access(interp, F_OK))
		fprintf(stderr, "linoxs: %s: needs %s, which is not in the "
			"guest's root (give one with --root)\n", argv[0], interp);
	else if (e == ENOEXEC && is_macho_file(prog))
		fprintf(stderr, "linoxs: %s: is a macOS program; linoxs runs Linux "
			"(arm64 ELF) programs\n", argv[0]);
	else if (e == ENOEXEC && elf_misaligned(prog))
		fprintf(stderr, "linoxs: %s: built for smaller pages than "
			"linoxs's %ld KiB (link with -z max-page-size=65536)\n",
			argv[0], sysconf(_SC_PAGESIZE) / 1024);
	else if (e == ELIBBAD && elf_interp(prog, interp, sizeof(interp)) &&
		 elf_misaligned(interp))
		fprintf(stderr, "linoxs: %s: its interpreter %s is built for "
			"smaller pages than linoxs's %ld KiB\n", argv[0], interp,
			sysconf(_SC_PAGESIZE) / 1024);
	else if (e == ENOENT && !strchr(argv[0], '/')) {
		const char *path = "";
		for (char **v = env; *v; v++)
			if (!strncmp(*v, "PATH=", 5))
				path = *v + 5;
		fprintf(stderr, "linoxs: %s: command not found in the guest "
			"(PATH=%s)\n", argv[0], path);
	}
	else
		fprintf(stderr, "linoxs: %s: %s\n", argv[0], strerror(e));
	fflush(stderr);
	if (isatty(2))
		tcdrain(2);
	give_up(e == ENOENT || e == ENOTDIR ? 127 : 126);
}

/*
 * x86-64 programs through QEMU's user mode (decision 0022), registered as
 * Docker's binfmt images do. F: the kernel opens QEMU now, from the
 * initramfs, so it serves every root and namespace after (containers,
 * systemd's, Compose services). P with QEMU's -binfmt-P name: argv[0] as the
 * program gave it. O and C: setuid programs (sudo) keep their rights.
 */
static void amd64(void)
{
	static const char rule[] =
		":qemu-x86_64:M::"
		"\\x7fELF\\x02\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\x3e\\x00:"
		"\\xff\\xff\\xff\\xff\\xff\\xfe\\xfe\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff:"
		"/qemu/x86_64-binfmt-P:POCF";
	const char *at = "/newroot/proc/sys/fs/binfmt_misc";

	if (access("/qemu/x86_64-binfmt-P", X_OK))
		die("amd64: QEMU is not in this initramfs (initramfs-amd64.cpio: tools/guest/build.sh)");
	must_mount("binfmt_misc", at, "binfmt_misc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	char reg[128];
	snprintf(reg, sizeof(reg), "%s/register", at);
	int fd = open(reg, O_WRONLY | O_CLOEXEC);
	if (fd < 0 || write(fd, rule, sizeof(rule) - 1) != (ssize_t)(sizeof(rule) - 1))
		die("amd64: registering QEMU: %s", strerror(errno));
	close(fd);
	if (debug)
		say("x86-64 programs run under QEMU");
}

int main(void)
{
	char **argv, **env, **vols;
	const char *root = getenv("LINOXS_ROOT"), *cwd = getenv("LINOXS_CWD");
	const char *rootdev = getenv("LINOXS_ROOTDEV"), *name = getenv("LINOXS_NAME");
	int sessions = getenv("LINOXS_SESSIONS") != NULL, status;

	debug = getenv("LINOXS_DEBUG") && !strcmp(getenv("LINOXS_DEBUG"), "1");
	argv = decode_list(getenv("LINOXS_ARGV"));
	env = decode_list(getenv("LINOXS_ENV"));
	vols = decode_list(getenv("LINOXS_VOL"));
	if (!argv[0] && !sessions)
		die("no program to run (LINOXS_ARGV is empty)");

	mkdir("/dev", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	setup_stdio();

	loopback_up();
	if (!name || !*name)
		name = "linoxs";
	sethostname(name, strlen(name));

	/* The new root */
	mkdir("/newroot", 0755);
	if (rootdev && getenv("LINOXS_ROOTRW")) {
		mount_disk(rootdev, "/newroot");
	} else if ((root && *root) || rootdev) {
		mkdir("/lower", 0755);
		mkdir("/rw", 0755);
		if (rootdev)
			must_mount(rootdev, "/lower", "ext4", MS_RDONLY, NULL);
		else
			must_mount("none", "/lower", "hostfs", MS_RDONLY,
				   decode_list(root)[0]);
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
	/* devtmpfs does not make these; programs and images rely on them
	 * (e.g. logs sent to /dev/stdout) */
	symlink("/proc/self/fd", "/newroot/dev/fd");
	symlink("/proc/self/fd/0", "/newroot/dev/stdin");
	symlink("/proc/self/fd/1", "/newroot/dev/stdout");
	symlink("/proc/self/fd/2", "/newroot/dev/stderr");
	/* udev's work elsewhere: users may mount their own (sshfs, AppImages) */
	chmod("/newroot/dev/fuse", 0666);
	/* ptys (tmux, script, sshd) and POSIX shared memory/semaphores
	 * (Python multiprocessing, sem_open), as on any Linux system */
	mkdir("/newroot/dev/pts", 0755);
	must_mount("devpts", "/newroot/dev/pts", "devpts", 0, "gid=5,mode=620,ptmxmode=666");
	char shm[64] = "mode=1777";
	if (setting("shm-size"))
		snprintf(shm, sizeof(shm), "mode=1777,size=%s", setting("shm-size"));
	mkdir("/newroot/dev/shm", 01777);
	must_mount("tmpfs", "/newroot/dev/shm", "tmpfs", MS_NOSUID | MS_NODEV, shm);
	must_mount("proc", "/newroot/proc", "proc", 0, NULL);
	if (getenv("LINOXS_ARCH") && !strcmp(getenv("LINOXS_ARCH"), "amd64"))
		amd64();
	must_mount("sysfs", "/newroot/sys", "sysfs", 0, NULL);
	/* container runtimes (runc, dockerd) and systemd expect cgroup v2 here */
	must_mount("none", "/newroot/sys/fs/cgroup", "cgroup2",
		   MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	if (!rootdev)	/* an image's own /tmp stays visible, as in docker */
		must_mount("tmpfs", "/newroot/tmp", "tmpfs", 0, "mode=1777");
	if (getenv("LINOXS_NET") && !strcmp(getenv("LINOXS_NET"), "1")) {
		network_up();
		char conf[2048];
		resolv_conf(conf, sizeof(conf));
		write_file("/newroot/etc/resolv.conf", conf, 1);
	}

	hosts_file();

	for (char **v = vols; *v; v++)
		add_volume(*v, (int)(v - vols));
	if (getenv("LINOXS_MAC") && *getenv("LINOXS_MAC"))
		mac_files(decode_list(getenv("LINOXS_MAC"))[0]);
	machine_settings();

	/* Move the new root over the initramfs, as switch_root does, rather
	 * than only chroot into it: a chrooted process may not create user
	 * namespaces (browser sandboxes, rootless containers). */
	if (chdir("/newroot") || mount(".", "/", NULL, MS_MOVE, NULL) ||
	    chroot(".") || chdir("/"))
		die("switching to the new root: %s", strerror(errno));
	setup_stdio();	/* again, from the new root's /dev, for ttyname() */
	if (sessions)
		serve_sessions();
	if (cwd && *cwd) {
		char **c = decode_list(cwd);
		if (chdir(c[0]))
			say("chdir %s: %s; staying in /", c[0], strerror(errno));
	}
	char **u = decode_list(getenv("LINOXS_USER"));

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
	if (child == 0)
		become(argv, env, u[0] ? u[0] : "", NULL);
	close(pfd[1]);
	char ignore;
	while (read(pfd[0], &ignore, 1) > 0)
		;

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

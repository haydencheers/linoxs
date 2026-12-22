// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-compose: the services of a Compose project in one machine (plan R.8,
 * decision 0021). Runs as root in the project's machine, an Alpine
 * environment with iproute2 and nftables; linoxs (cli/compose-run.c) gives it
 * the project's spec and asks it to carry out the commands below.
 *
 *   linoxs-compose up [SERVICE...] < SPEC   start them, in the spec's order
 *   linoxs-compose stop|start|restart [SERVICE...]
 *   linoxs-compose down                     stop all, unmount their disks
 *   linoxs-compose ps
 *   linoxs-compose logs [-f] [SERVICE...]
 *   linoxs-compose exec SERVICE PROGRAM [ARGS...]
 *
 * Each service: its image's disk (a /dev/ubdX of the machine) mounted at
 * /srv/compose/NAME/root; its own network namespace with a veth on the
 * bridge lnx0 (10.90.0.0/24, NAT to eth0); its own mount, PID, UTS and IPC
 * namespaces; /etc/hosts with every service's name. A supervisor process for
 * each keeps it going as its restart policy says and writes its output to
 * /srv/compose/NAME/log. Published ports reach the machine's 10.0.2.15 and
 * nftables sends them on to the service.
 *
 * Static, with no library beyond libc: it goes into whatever Alpine has.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TOP "/srv/compose"
#define MAX 32
#define MAXW 512

struct svc {
	char *name, *ip, *disk, *user, *workdir, *hostname, *restart;
	int stopsignal, tty, init;
	long stopgrace;			/* ms: stop signal, then this long, then SIGKILL */
	char *env[MAXW], *argv[MAXW], *mount_src[64], *mount_dst[64], *tmpfs[16];
	int nenv, nargv, nmount, mount_ro[64], ntmpfs;
	char *ports[64];		/* "tcp HOSTPORT CONTAINERPORT" */
	int nports;
	/* healthcheck, as docker's: health-cmd is its Test (CMD, CMD-SHELL) */
	char *health[MAXW];
	int nhealth, h_retries;
	long h_interval, h_timeout, h_start, h_start_interval;	/* ms */
	/* depends_on: wait for each of these, as its condition says */
	char *wait_for[MAX], *wait_cond[MAX];
	int nwait;
};

static struct svc svcs[MAX];
static int nsvcs;
static char *hosts_lines[MAX * 2];
static int nhosts;

static void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void die(const char *fmt, ...)
{
	va_list ap;
	fputs("linoxs-compose: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	exit(1);
}

static char *xstrdup(const char *s)
{
	char *d = strdup(s);
	if (!d)
		die("out of memory");
	return d;
}

static char *path(const char *svc, const char *file)
{
	static char p[4][512];
	static int k;
	k = (k + 1) % 4;
	snprintf(p[k], sizeof(p[k]), TOP "/%s/%s", svc, file);
	return p[k];
}

static void put_file(const char *p, const char *text)
{
	FILE *f = fopen(p, "w");
	if (!f || fputs(text, f) < 0 || fclose(f))
		die("%s: %s", p, strerror(errno));
}

static char *read_file(const char *p)
{
	static char b[4096];
	FILE *f = fopen(p, "r");
	size_t n = f ? fread(b, 1, sizeof(b) - 1, f) : 0;
	if (f)
		fclose(f);
	b[n] = 0;
	b[strcspn(b, "\n")] = 0;
	return f ? b : NULL;
}

static int run(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static int run(const char *fmt, ...)
{
	char cmd[4096];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(cmd, sizeof(cmd), fmt, ap);
	va_end(ap);
	return system(cmd);
}

/* ---- the spec ---- */

/* A value: to the end of the line, with \n, \t and \\ */
static char *unescape(char *s)
{
	char *o = s, *r = s;
	for (; *s; s++) {
		if (*s == '\\' && s[1]) {
			s++;
			*o++ = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s;
		} else {
			*o++ = *s;
		}
	}
	*o = 0;
	return r;
}

static void read_spec(FILE *f)
{
	char line[65536];
	struct svc *s = NULL;

	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		char *sp = strchr(line, ' ');
		char *v = sp ? (*sp = 0, unescape(sp + 1)) : line + strlen(line);
		const char *k = line;
		if (!strcmp(k, "service")) {
			if (nsvcs == MAX)
				die("more than %d services", MAX);
			s = &svcs[nsvcs++];
			memset(s, 0, sizeof(*s));
			s->name = xstrdup(v);
			s->stopsignal = SIGTERM;
			s->stopgrace = 10000;		/* docker's */
			s->restart = "no";
			s->h_retries = 3;		/* docker's */
			s->h_interval = s->h_timeout = 30000;
			s->h_start_interval = 5000;
			continue;
		}
		if (!strcmp(k, "hosts")) {
			if (nhosts < MAX * 2)
				hosts_lines[nhosts++] = xstrdup(v);
			continue;
		}
		if (!s)
			continue;
		if (!strcmp(k, "ip")) s->ip = xstrdup(v);
		else if (!strcmp(k, "disk")) s->disk = xstrdup(v);
		else if (!strcmp(k, "user")) s->user = xstrdup(v);
		else if (!strcmp(k, "workdir")) s->workdir = xstrdup(v);
		else if (!strcmp(k, "hostname")) s->hostname = xstrdup(v);
		else if (!strcmp(k, "restart")) s->restart = xstrdup(v);
		else if (!strcmp(k, "stopsignal")) s->stopsignal = atoi(v);
		else if (!strcmp(k, "tty")) s->tty = atoi(v);
		else if (!strcmp(k, "stopgrace")) s->stopgrace = atol(v);
		else if (!strcmp(k, "init")) s->init = atoi(v);
		else if (!strcmp(k, "env") && s->nenv < MAXW - 1) s->env[s->nenv++] = xstrdup(v);
		else if (!strcmp(k, "arg") && s->nargv < MAXW - 1) s->argv[s->nargv++] = xstrdup(v);
		else if (!strcmp(k, "mount-src") && s->nmount < 64) s->mount_src[s->nmount] = xstrdup(v);
		else if (!strcmp(k, "mount-dst") && s->nmount < 64) s->mount_dst[s->nmount] = xstrdup(v);
		else if (!strcmp(k, "mount-ro") && s->nmount < 64) s->mount_ro[s->nmount++] = atoi(v);
		else if (!strcmp(k, "tmpfs") && s->ntmpfs < 16) s->tmpfs[s->ntmpfs++] = xstrdup(v);
		else if (!strcmp(k, "port") && s->nports < 64) s->ports[s->nports++] = xstrdup(v);
		else if (!strcmp(k, "health-cmd") && s->nhealth < MAXW - 1) s->health[s->nhealth++] = xstrdup(v);
		else if (!strcmp(k, "health-interval")) s->h_interval = atol(v);
		else if (!strcmp(k, "health-timeout")) s->h_timeout = atol(v);
		else if (!strcmp(k, "health-start-period")) s->h_start = atol(v);
		else if (!strcmp(k, "health-start-interval")) s->h_start_interval = atol(v);
		else if (!strcmp(k, "health-retries")) s->h_retries = atoi(v);
		else if (!strcmp(k, "wait") && s->nwait < MAX) {
			char *sp2 = strchr(v, ' ');
			if (sp2) {
				*sp2 = 0;
				s->wait_cond[s->nwait] = xstrdup(sp2 + 1);
				s->wait_for[s->nwait++] = xstrdup(v);
			}
		}
	}
}

static void load_spec(void)
{
	FILE *f = fopen(TOP "/spec", "r");
	if (!f)
		die("no project here: linoxs compose up first");
	read_spec(f);
	fclose(f);
}

static struct svc *find(const char *name)
{
	for (int i = 0; i < nsvcs; i++)
		if (!strcmp(svcs[i].name, name))
			return &svcs[i];
	die("no such service: %s", name);
}

/* ---- the network ---- */

static void network(void)
{
	/* No bridge: the machine has started afresh. What the last one left on
	 * its disk (/run is kept) is stale: namespaces, and process numbers
	 * that may be another's now. */
	if (run("ip link show lnx0 >/dev/null 2>&1")) {
		for (int i = 0; i < nsvcs; i++) {
			unlink(path(svcs[i].name, "pid"));
			unlink(path(svcs[i].name, "supervisor"));
		}
		run("for f in /run/netns/lc-*; do [ -e \"$f\" ] && { umount -l \"$f\" 2>/dev/null; rm -f \"$f\"; }; done; true");
	}
	run("ip link show lnx0 >/dev/null 2>&1 || { ip link add lnx0 type bridge && "
	    "ip addr add 10.90.0.1/24 dev lnx0 && ip link set lnx0 up; }");
	put_file("/proc/sys/net/ipv4/ip_forward", "1\n");
	/* Our table, made afresh: NAT out, and the published ports in */
	FILE *f = fopen(TOP "/nft", "w");
	if (!f)
		die("%s/nft: %s", TOP, strerror(errno));
	fprintf(f, "table ip linoxs_compose\ndelete table ip linoxs_compose\n"
		"table ip linoxs_compose {\n"
		"  chain post { type nat hook postrouting priority 100; ip saddr 10.90.0.0/24 oifname \"eth0\" masquerade; }\n"
		"  chain pre { type nat hook prerouting priority -100;\n");
	for (int i = 0; i < nsvcs; i++)
		for (int k = 0; k < svcs[i].nports; k++) {
			char proto[8];
			int hp, cp;
			if (sscanf(svcs[i].ports[k], "%7s %d %d", proto, &hp, &cp) == 3)
				fprintf(f, "    %s dport %d dnat to %s:%d;\n", proto, hp, svcs[i].ip, cp);
		}
	fprintf(f, "  }\n  chain out { type nat hook output priority -100;\n");
	for (int i = 0; i < nsvcs; i++)
		for (int k = 0; k < svcs[i].nports; k++) {
			char proto[8];
			int hp, cp;
			if (sscanf(svcs[i].ports[k], "%7s %d %d", proto, &hp, &cp) == 3)
				fprintf(f, "    ip daddr 10.0.2.15 %s dport %d dnat to %s:%d;\n", proto, hp, svcs[i].ip, cp);
		}
	fprintf(f, "  }\n}\n");
	fclose(f);
	if (run("nft -f " TOP "/nft"))
		die("nftables did not take the rules (" TOP "/nft)");
}

static void service_net(struct svc *s)
{
	char ns[64];
	snprintf(ns, sizeof(ns), "lc-%s", s->name);
	if (!run("ip -n %s link show eth0 >/dev/null 2>&1", ns))
		return;		/* there, and working */
	run("ip netns del %s 2>/dev/null; rm -f /run/netns/%s", ns, ns);
	/* the host end's name: at most 15 characters */
	char host[16];
	snprintf(host, sizeof(host), "lv%d", (int)(s - svcs));
	if (run("ip netns add %s && ip link add %s type veth peer name eth0 netns %s && "
		"ip link set %s master lnx0 up && "
		"ip -n %s addr add %s/24 dev eth0 && ip -n %s link set eth0 up && ip -n %s link set lo up && "
		"ip -n %s route add default via 10.90.0.1", ns, host, ns, host, ns, s->ip, ns, ns, ns))
		die("%s: the network did not come up", s->name);
}

/* ---- a service ---- */

static void mount_root(struct svc *s)
{
	char *root = path(s->name, "root");
	mkdir(TOP, 0755);
	mkdir(path(s->name, ""), 0755);
	mkdir(root, 0755);
	if (!run("mountpoint -q %s", root))
		return;
	/* the root's volume, which the machine has mounted (cli/compose-run.c) */
	if (mount(s->disk, root, NULL, MS_BIND, NULL))
		die("%s: its root %s: %s", s->name, s->disk, strerror(errno));
}

/* USER as uid, gid and groups, from the service's own /etc/passwd */
static void who(const char *root, const char *user, uid_t *uid, gid_t *gid, const char **home)
{
	char u[256], g[256] = "";
	*uid = 0, *gid = 0, *home = "/";
	if (!user || !*user)
		user = "root";
	snprintf(u, sizeof(u), "%s", user);
	char *colon = strchr(u, ':');
	if (colon) {
		*colon = 0;
		snprintf(g, sizeof(g), "%s", colon + 1);
	}
	char p[512];
	snprintf(p, sizeof(p), "%s/etc/passwd", root);
	FILE *f = fopen(p, "r");
	struct passwd *pw;
	int found = 0, numeric = isdigit((unsigned char)*u);
	if (numeric)
		*uid = (uid_t)atoi(u);
	while (f && (pw = fgetpwent(f)))
		if ((numeric && pw->pw_uid == *uid) || (!numeric && !strcmp(pw->pw_name, u))) {
			*uid = pw->pw_uid, *gid = pw->pw_gid, *home = xstrdup(pw->pw_dir);
			found = 1;
			break;
		}
	if (f)
		fclose(f);
	if (!found && !numeric)
		die("user %s: not in %s", u, p);
	if (*g) {
		if (isdigit((unsigned char)*g)) {
			*gid = (gid_t)atoi(g);
		} else {
			snprintf(p, sizeof(p), "%s/etc/group", root);
			f = fopen(p, "r");
			struct group *gr;
			found = 0;
			while (f && (gr = fgetgrent(f)))
				if (!strcmp(gr->gr_name, g)) {
					*gid = gr->gr_gid;
					found = 1;
					break;
				}
			if (f)
				fclose(f);
			if (!found)
				die("group %s: not in %s", g, p);
		}
	}
}

static void bind_file(const char *from, const char *root, const char *to)
{
	char p[512];
	snprintf(p, sizeof(p), "%s%s", root, to);
	struct stat st;
	if (lstat(p, &st) || S_ISLNK(st.st_mode)) {	/* a link: to the image's own file; replaced */
		unlink(p);
		close(open(p, O_WRONLY | O_CREAT, 0644));
	}
	mount(from, p, NULL, MS_BIND, NULL);
}

/* In the child: the service's namespaces, files, user; then its program */
/* init: true, as docker's --init. PID 1 of a PID namespace gets only the
 * signals it has a handler for, so a program that has none for SIGTERM would
 * not stop until killed. Here PID 1 stays ours: it passes every signal on
 * to the program, takes in orphans, and ends with the program's status. */
static pid_t init_child;
static void pass_on(int sig) { if (init_child > 0) kill(init_child, sig); }

static void be_init(void)
{
	sigset_t all, old;
	sigfillset(&all);
	sigprocmask(SIG_SETMASK, &all, &old);
	pid_t c = fork();
	if (c < 0)
		die("fork: %s", strerror(errno));
	if (c == 0) {
		sigprocmask(SIG_SETMASK, &old, NULL);
		return;		/* the program */
	}
	init_child = c;
	struct sigaction sa = { .sa_handler = pass_on, .sa_flags = SA_RESTART };
	for (int sig = 1; sig < 32; sig++)
		if (sig != SIGKILL && sig != SIGSTOP && sig != SIGCHLD)
			sigaction(sig, &sa, NULL);
	sigprocmask(SIG_SETMASK, &old, NULL);
	prctl(PR_SET_NAME, "init");
	for (;;) {
		int st;
		pid_t r = waitpid(-1, &st, 0);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			_exit(1);
		if (r == c)
			_exit(WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
	}
}

static void enter(struct svc *s, char **argv, int is_exec)
{
	char *root = path(s->name, "root");
	uid_t uid;
	gid_t gid;
	const char *home;

	who(root, s->user, &uid, &gid, &home);
	if (!is_exec) {
		char ns[128];
		snprintf(ns, sizeof(ns), "/run/netns/lc-%s", s->name);
		int nfd = open(ns, O_RDONLY | O_CLOEXEC);
		if (nfd < 0 || setns(nfd, CLONE_NEWNET))
			die("%s: its network: %s", s->name, strerror(errno));
		close(nfd);
		if (unshare(CLONE_NEWNS | CLONE_NEWUTS | CLONE_NEWIPC | CLONE_NEWPID))
			die("%s: namespaces: %s", s->name, strerror(errno));
		pid_t pid = fork();
		if (pid < 0)
			die("fork: %s", strerror(errno));
		if (pid > 0) {		/* waits, and passes on what it gets */
			int st;
			char line[32];
			snprintf(line, sizeof(line), "%d\n", (int)pid);	/* for exec */
			put_file(path(s->name, "pid"), line);
			for (int sig = 1; sig < 32; sig++)
				if (sig != SIGCHLD && sig != SIGKILL && sig != SIGSTOP)
					signal(sig, SIG_IGN);
			while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
				;
			_exit(WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
		}
		/* PID 1 of the service */
		mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
		char p[512];
		snprintf(p, sizeof(p), "%s/proc", root);
		mkdir(p, 0555);
		mount("proc", p, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
		snprintf(p, sizeof(p), "%s/sys", root);
		mkdir(p, 0555);
		mount("sysfs", p, "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_RDONLY, NULL);
		snprintf(p, sizeof(p), "%s/dev", root);
		mkdir(p, 0755);
		mount("/dev", p, NULL, MS_BIND | MS_REC, NULL);
		snprintf(p, sizeof(p), "%s/dev/shm", root);
		mkdir(p, 01777);
		mount("shm", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");
		snprintf(p, sizeof(p), "%s/etc", root);
		mkdir(p, 0755);
		bind_file(path(s->name, "hosts"), root, "/etc/hosts");
		bind_file(path(s->name, "hostname"), root, "/etc/hostname");
		bind_file("/etc/resolv.conf", root, "/etc/resolv.conf");
		for (int i = 0; i < s->nmount; i++) {
			snprintf(p, sizeof(p), "%s%s", root, s->mount_dst[i]);
			struct stat st;
			if (!stat(s->mount_src[i], &st) && !S_ISDIR(st.st_mode)) {
				if (access(p, F_OK))
					close(open(p, O_WRONLY | O_CREAT, 0644));
			} else {
				run("mkdir -p '%s'", p);
			}
			if (mount(s->mount_src[i], p, NULL, MS_BIND | MS_REC, NULL))
				die("%s: %s on %s: %s", s->name, s->mount_src[i], s->mount_dst[i], strerror(errno));
			if (s->mount_ro[i])
				mount(NULL, p, NULL, MS_BIND | MS_REMOUNT | MS_RDONLY, NULL);
		}
		for (int i = 0; i < s->ntmpfs; i++) {
			snprintf(p, sizeof(p), "%s%s", root, s->tmpfs[i]);
			run("mkdir -p '%s'", p);
			mount("tmpfs", p, "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");
		}
		const char *hn = s->hostname ? s->hostname : s->name;
		sethostname(hn, strlen(hn));
		if (chroot(root) || chdir("/"))
			die("%s: chroot: %s", s->name, strerror(errno));
	} else {
		/* exec: into the namespaces of the running one */
		char *pidtext = read_file(path(s->name, "pid"));
		int pid = pidtext ? atoi(pidtext) : 0;
		if (pid <= 0 || kill(pid, 0))
			die("service %s is not running", s->name);
		static const char *const kinds[] = { "net", "uts", "ipc", "pid", "mnt" };
		int fds[5];
		char p[128];
		for (int i = 0; i < 5; i++) {
			snprintf(p, sizeof(p), "/proc/%d/ns/%s", pid, kinds[i]);
			fds[i] = open(p, O_RDONLY | O_CLOEXEC);
		}
		snprintf(p, sizeof(p), "/proc/%d/root", pid);
		int rfd = open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		for (int i = 0; i < 5; i++)
			if (fds[i] < 0 || setns(fds[i], 0))
				die("%s: entering its %s namespace: %s", s->name, kinds[i], strerror(errno));
		if (rfd < 0 || fchdir(rfd) || chroot("."))
			die("%s: its root: %s", s->name, strerror(errno));
		pid_t c = fork();		/* to be in its PID namespace */
		if (c < 0)
			die("fork: %s", strerror(errno));
		if (c > 0) {
			int st;
			signal(SIGINT, SIG_IGN);
			signal(SIGQUIT, SIG_IGN);
			while (waitpid(c, &st, 0) < 0 && errno == EINTR)
				;
			exit(WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
		}
	}
	if (s->workdir && *s->workdir && chdir(s->workdir))
		fprintf(stderr, "linoxs-compose: %s: working directory %s: %s\n", s->name, s->workdir, strerror(errno));
	if (setgroups(0, NULL) || setgid(gid) || setuid(uid))
		die("%s: user %s: %s", s->name, s->user ? s->user : "root", strerror(errno));
	/* the environment: the service's, with HOME and PATH if it has none */
	char **env = calloc(MAXW + 4, sizeof(char *));
	int ne = 0, has_home = 0, has_path = 0;
	for (int i = 0; i < s->nenv; i++) {
		has_home |= !strncmp(s->env[i], "HOME=", 5);
		has_path |= !strncmp(s->env[i], "PATH=", 5);
		env[ne++] = s->env[i];
	}
	if (!has_home) {
		char *h = NULL;
		if (asprintf(&h, "HOME=%s", home) > 0)
			env[ne++] = h;
	}
	if (!has_path)
		env[ne++] = "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
	if (is_exec == 1)
		env[ne++] = "TERM=xterm";
	env[ne] = NULL;
	environ = env;
	if (!argv[0])
		die("%s: no program (the image has none, nor the compose file)", s->name);
	if (s->init && !is_exec)
		be_init();
	execvp(argv[0], argv);
	fprintf(stderr, "linoxs-compose: %s: %s: %s\n", s->name, argv[0], strerror(errno));
	_exit(errno == ENOENT ? 127 : 126);
}

static volatile sig_atomic_t stop_asked;
static void on_stop(int sig) { (void)sig; stop_asked = 1; }

static int has_health(const struct svc *s)
{
	return s->nhealth >= 1 && strcmp(s->health[0], "NONE") &&
	       (s->nhealth >= 2 || !strcmp(s->health[0], "CMD-SHELL"));
}

static long ms_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void put_health(struct svc *s, const char *word)
{
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.new", path(s->name, "health"));
	put_file(tmp, word);
	rename(tmp, path(s->name, "health"));
}

/* One check, in the service's namespaces: its process group's id */
static pid_t health_check(struct svc *s)
{
	pid_t pid = fork();
	if (pid)
		return pid;
	setpgid(0, 0);		/* so that a check that takes too long goes as a whole */
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	int null = open("/dev/null", O_RDWR);
	dup2(null, 0);
	dup2(null, 1);
	dup2(null, 2);
	char *argv[MAXW + 3];
	int n = 0;
	if (!strcmp(s->health[0], "CMD-SHELL")) {
		argv[n++] = "/bin/sh";
		argv[n++] = "-c";
		argv[n++] = s->nhealth > 1 ? s->health[1] : "";
	} else {
		for (int i = 1; i < s->nhealth; i++)
			argv[n++] = s->health[i];
	}
	argv[n] = NULL;
	enter(s, argv, 2);
	_exit(127);
}

struct health {
	long started, next, check_began;
	pid_t check;
	int failures, healthy;
};

/* Health while the service runs: as docker's. In the start period a
 * failure does not count, and checks come each start_interval; after it,
 * each interval, and retries failures in a row make it unhealthy. */
static void health_turn(struct svc *s, struct health *h)
{
	long now = ms_now();
	int in_start = now - h->started < s->h_start;

	if (h->check) {
		int st;
		pid_t r = waitpid(h->check, &st, WNOHANG);
		int done = r == h->check, ok = done && WIFEXITED(st) && !WEXITSTATUS(st);
		if (!done && now - h->check_began >= s->h_timeout) {
			kill(-h->check, SIGKILL);
			waitpid(h->check, &st, 0);
			done = 1;
		}
		if (!done)
			return;
		h->check = 0;
		if (ok) {
			h->failures = 0;
			h->healthy = 1;
			put_health(s, "healthy\n");
		} else if (!in_start && ++h->failures >= s->h_retries) {
			h->healthy = 0;
			put_health(s, "unhealthy\n");
		}
		h->next = now + (in_start && !h->healthy && s->h_start_interval ? s->h_start_interval : s->h_interval);
		return;
	}
	if (now >= h->next) {
		h->check_began = now;
		h->check = health_check(s);
	}
}

static void state(struct svc *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void state(struct svc *s, const char *fmt, ...)
{
	char b[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.new", path(s->name, "state"));
	put_file(tmp, b);
	rename(tmp, path(s->name, "state"));
}

/* The supervisor: runs the service as long as its policy says */
static void supervise(struct svc *s)
{
	long wait_ms = 0;
	int count = 0;

	prctl(PR_SET_NAME, "compose-svc");
	signal(SIGTERM, on_stop);
	signal(SIGINT, on_stop);
	signal(SIGHUP, SIG_IGN);
	for (;;) {
		int log = open(path(s->name, "log"), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
		struct timespec t0;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		pid_t pid = fork();
		if (pid == 0) {
			signal(SIGTERM, SIG_DFL);
			signal(SIGINT, SIG_DFL);
			int null = open("/dev/null", O_RDONLY);
			dup2(null, 0);
			dup2(log, 1);
			dup2(log, 2);
			enter(s, s->argv, 0);
		}
		close(log);
		if (pid < 0)
			die("fork: %s", strerror(errno));
		state(s, "running %ld\n", (long)time(NULL));
		int st = 0, killed = 0;
		struct timespec asked = { 0 };
		struct health h = { .started = ms_now() };
		h.next = h.started + (s->h_start && s->h_start_interval ? s->h_start_interval : s->h_interval);
		if (has_health(s))
			put_health(s, "starting\n");
		for (;;) {
			pid_t r = waitpid(pid, &st, WNOHANG);
			if (r == pid)
				break;
			if (has_health(s) && !stop_asked && read_file(path(s->name, "pid")))
				health_turn(s, &h);
			if (stop_asked && !killed) {
				char *pt = read_file(path(s->name, "pid"));
				int inner = pt ? atoi(pt) : 0;
				if (!asked.tv_sec) {
					clock_gettime(CLOCK_MONOTONIC, &asked);
					if (inner > 0)
						kill(inner, s->stopsignal);
				} else {
					struct timespec now;
					clock_gettime(CLOCK_MONOTONIC, &now);
					if ((now.tv_sec - asked.tv_sec) * 1000 +
					    (now.tv_nsec - asked.tv_nsec) / 1000000 >= s->stopgrace) {	/* then SIGKILL, as docker */
						if (inner > 0)
							kill(inner, SIGKILL);
						killed = 1;
					}
				}
			}
			usleep(50000);
		}
		int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
		if (h.check) {
			kill(-h.check, SIGKILL);
			waitpid(h.check, NULL, 0);
		}
		unlink(path(s->name, "health"));
		unlink(path(s->name, "pid"));
		state(s, "exited %d %ld\n", code, (long)time(NULL));
		struct timespec t1;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		if (stop_asked)
			break;
		int again = !strcmp(s->restart, "always") || !strcmp(s->restart, "unless-stopped") ||
			    (!strncmp(s->restart, "on-failure", 10) && code != 0);
		if (!strncmp(s->restart, "on-failure:", 11) && count >= atoi(s->restart + 11))
			again = 0;
		if (!again)
			break;
		count++;
		wait_ms = t1.tv_sec - t0.tv_sec >= 10 || !wait_ms ? 100 : wait_ms * 2 > 60000 ? 60000 : wait_ms * 2;
		state(s, "restarting %d %ld\n", code, (long)time(NULL));
		for (long w = 0; w < wait_ms && !stop_asked; w += 50)
			usleep(50000);
		if (stop_asked)
			break;
	}
	unlink(path(s->name, "supervisor"));
	exit(0);
}

static int supervisor_pid(struct svc *s)
{
	char *t = read_file(path(s->name, "supervisor"));
	int pid = t ? atoi(t) : 0;
	return pid > 0 && !kill(pid, 0) ? pid : 0;
}

static void ps(void);

/* depends_on's conditions: what S waits for before it starts */
static void wait_for(struct svc *s)
{
	for (int i = 0; i < s->nwait; i++) {
		struct svc *d = find(s->wait_for[i]);
		const char *c = s->wait_cond[i];
		int told = 0;
		if (!strcmp(c, "service_started"))
			continue;
		if (!strcmp(c, "service_healthy") && !has_health(d))
			die("%s depends on %s being healthy, but %s has no healthcheck", s->name, d->name, d->name);
		for (;;) {
			char *st = read_file(path(d->name, "state"));
			char word[32] = "";
			int code = -1;
			if (st)
				sscanf(st, "%31s %d", word, &code);
			if (!strcmp(c, "service_completed_successfully")) {
				if (!strcmp(word, "exited") && !supervisor_pid(d)) {
					if (code)
						die("dependency failed: %s exited with %d", d->name, code);
					break;
				}
			} else {
				char *h = read_file(path(d->name, "health"));
				if (h && !strcmp(h, "healthy"))
					break;
				if (h && !strcmp(h, "unhealthy"))
					die("dependency failed to start: %s is unhealthy", d->name);
				if (!supervisor_pid(d) || !strcmp(word, "exited"))
					die("dependency failed to start: %s is not running", d->name);
			}
			if (!told++)
				fprintf(stderr, " Service %s  Waiting (for %s)\n", s->name, d->name);
			usleep(100000);
		}
	}
}

static void start(struct svc *s)
{
	if (supervisor_pid(s))
		return;
	wait_for(s);
	mount_root(s);
	service_net(s);
	char hosts[8192] = "127.0.0.1\tlocalhost\n::1\tlocalhost ip6-localhost ip6-loopback\n";
	for (int i = 0; i < nhosts; i++)
		snprintf(hosts + strlen(hosts), sizeof(hosts) - strlen(hosts), "%s\n", hosts_lines[i]);
	put_file(path(s->name, "hosts"), hosts);
	char hn[256];
	snprintf(hn, sizeof(hn), "%s\n", s->hostname ? s->hostname : s->name);
	put_file(path(s->name, "hostname"), hn);
	state(s, "starting %ld\n", (long)time(NULL));
	pid_t pid = fork();
	if (pid < 0)
		die("fork: %s", strerror(errno));
	if (pid == 0) {
		setsid();
		if (fork())
			_exit(0);
		int null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		char me[32];
		snprintf(me, sizeof(me), "%d\n", (int)getpid());
		put_file(path(s->name, "supervisor"), me);
		supervise(s);
	}
	waitpid(pid, NULL, 0);
	for (int i = 0; i < 200 && !read_file(path(s->name, "pid")); i++) {	/* started, or ended */
		char *st = read_file(path(s->name, "state"));
		if (st && strncmp(st, "starting", 8) && strncmp(st, "running", 7))
			break;
		usleep(10000);
	}
}

static void stop(struct svc *s)
{
	int pid = supervisor_pid(s);
	if (!pid)
		return;
	kill(pid, SIGTERM);
	for (long i = 0; i < (s->stopgrace + 3000) / 10 && !kill(pid, 0); i++)	/* its grace, then a little */
		usleep(10000);
}

/* SERVICE... or all, in the spec's order (or the other way) */
static void each(int argc, char **argv, void (*f)(struct svc *), int backwards)
{
	if (argc) {
		for (int i = 0; i < argc; i++)
			f(find(argv[i]));
		return;
	}
	for (int i = 0; i < nsvcs; i++)
		f(&svcs[backwards ? nsvcs - 1 - i : i]);
}

static void ps(void)
{
	printf("%-20s %-20s %-8s %s\n", "SERVICE", "STATE", "PID", "PORTS");
	for (int i = 0; i < nsvcs; i++) {
		struct svc *s = &svcs[i];
		char *st = read_file(path(s->name, "state"));
		char word[32] = "created";
		int code = 0;
		if (st)
			sscanf(st, "%31s %d", word, &code);
		if (!supervisor_pid(s) && strcmp(word, "exited"))
			snprintf(word, sizeof(word), "stopped");
		char *pid = read_file(path(s->name, "pid"));
		pid = pid ? xstrdup(pid) : NULL;	/* read_file's buffer is one */
		char shown[48];
		char *h = read_file(path(s->name, "health"));
		if (!strcmp(word, "exited") || !strcmp(word, "restarting"))
			snprintf(shown, sizeof(shown), "%s (%d)", word, code);
		else if (h && *h && !strcmp(word, "running"))
			snprintf(shown, sizeof(shown), "%s (%s)", word, h);
		else
			snprintf(shown, sizeof(shown), "%s", word);
		printf("%-20s %-20s %-8s", s->name, shown, pid && strcmp(word, "running") == 0 ? pid : "-");
		for (int k = 0; k < s->nports; k++) {
			char proto[8];
			int hp, cp;
			if (sscanf(s->ports[k], "%7s %d %d", proto, &hp, &cp) == 3)
				printf("%s%d->%d/%s", k ? ", " : " ", hp, cp, proto);
		}
		printf("\n");
	}
}

/* logs: each line with its service's name, as compose */
static int logs(int argc, char **argv)
{
	int follow = 0, from = 0;
	struct svc *chosen[MAX];
	int n = 0;
	if (argc && (!strcmp(argv[0], "-f") || !strcmp(argv[0], "--follow")))
		follow = 1, from = 1;
	for (int i = from; i < argc; i++)
		chosen[n++] = find(argv[i]);
	if (!n)
		for (int i = 0; i < nsvcs; i++)
			chosen[n++] = &svcs[i];
	size_t width = 0;
	for (int i = 0; i < n; i++)
		if (strlen(chosen[i]->name) > width)
			width = strlen(chosen[i]->name);
	FILE *fs[MAX];
	char part[MAX][4096];
	size_t plen[MAX];
	for (int i = 0; i < n; i++) {
		fs[i] = fopen(path(chosen[i]->name, "log"), "r");
		plen[i] = 0;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (;;) {
		int any = 0;
		for (int i = 0; i < n; i++) {
			if (!fs[i] && !(fs[i] = fopen(path(chosen[i]->name, "log"), "r")))
				continue;
			int c;
			while ((c = fgetc(fs[i])) != EOF) {
				any = 1;
				if (plen[i] < sizeof(part[i]) - 1)
					part[i][plen[i]++] = (char)c;
				if (c == '\n') {
					printf("%-*s | %.*s", (int)width, chosen[i]->name, (int)plen[i], part[i]);
					plen[i] = 0;
				}
			}
			clearerr(fs[i]);
		}
		if (!follow)
			break;
		if (!any)
			usleep(100000);
	}
	for (int i = 0; i < n; i++)
		if (plen[i])
			printf("%-*s | %.*s\n", (int)width, chosen[i]->name, (int)plen[i], part[i]);
	return 0;
}

static void down_one(struct svc *s)
{
	stop(s);
	run("umount -l %s 2>/dev/null; ip netns del lc-%s 2>/dev/null; true", path(s->name, "root"), s->name);
}

int main(int argc, char **argv)
{
	if (argc < 2)
		die("usage: linoxs-compose up|stop|start|restart|down|ps|logs|exec ...");
	const char *w = argv[1];
	signal(SIGPIPE, SIG_DFL);
	load_spec();		/* written by linoxs (cli/compose-run.c) */
	if (!strcmp(w, "up") || !strcmp(w, "start")) {
		network();
		each(argc - 2, argv + 2, start, 0);
	} else if (!strcmp(w, "stop")) {
		each(argc - 2, argv + 2, stop, 1);
	} else if (!strcmp(w, "restart")) {
		each(argc - 2, argv + 2, stop, 1);
		network();
		each(argc - 2, argv + 2, start, 0);
	} else if (!strcmp(w, "down")) {
		each(0, NULL, down_one, 1);
		run("ip link del lnx0 2>/dev/null; nft delete table ip linoxs_compose 2>/dev/null; true");
	} else if (!strcmp(w, "ps")) {
		ps();
	} else if (!strcmp(w, "logs")) {
		return logs(argc - 2, argv + 2);
	} else if (!strcmp(w, "exec") && argc >= 4) {
		enter(find(argv[2]), argv + 3, 1);
	} else {
		die("%s: not a command here", w);
	}
	return 0;
}

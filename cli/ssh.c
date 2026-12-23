// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs ssh: environments for editors that work over SSH (decision 0015).
 *
 * There is no port and no service: ssh's ProxyCommand is linoxs ssh --stdio,
 * which runs the environment's own sshd for one connection, on stdin and
 * stdout. $LINOXS_HOME/ssh holds a key pair only for this, and a config with
 * the host names *.linoxs. envs/NAME/ssh says that NAME has an sshd.
 */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "env.h"

#define SUFFIX ".linoxs"
extern char **environ;

/* For the shell in ProxyCommand, where ssh reads % too */
static char *quoted(const char *s)
{
	struct buf b = { 0 };

	puts_(&b, "'");
	for (; *s; s++)
		puts_(&b, *s == '\'' ? "'\\''" : *s == '%' ? "%%" : (char[]){ *s, 0 });
	puts_(&b, "'");
	put(&b, "", 1);
	return b.s;
}

static char *slurp(const char *path)
{
	struct buf b = { 0 };
	char part[4096];
	size_t n;
	FILE *f = fopen(path, "r");

	if (!f)
		return NULL;
	while ((n = fread(part, 1, sizeof(part), f)) > 0)
		put(&b, part, n);
	if (ferror(f))
		fail("%s: %s", path, strerror(errno));
	fclose(f);
	put(&b, "", 1);
	return b.s;
}

/* All of PATH at once, or as it was */
static void replace(const char *path, const char *text, mode_t mode)
{
	char *next = xasprintf("%s.linoxs-%d", path, getpid());
	int fd = open(next, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
	size_t len = strlen(text);

	if (fd < 0 || write(fd, text, len) != (ssize_t)len || fchmod(fd, mode) || close(fd) || rename(next, path)) {
		int e = errno;
		unlink(next);
		fail("%s: %s", path, strerror(e));
	}
}

/* The key and the config. Returns the config's path. */
static char *prepare(void)
{
	char *dir = xasprintf("%s/ssh", home()), *key = xasprintf("%s/key", dir);
	char *path = xasprintf("%s/config", dir), *who = person_here(), *was;

	if (mkdir(dir, 0700) && errno != EEXIST)
		fail("%s: %s", dir, strerror(errno));
	if (access(key, F_OK)) {
		/* under another name first: two may do this at once */
		char *mine = xasprintf("%s.%d", key, getpid());
		char *argv[] = { "ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "linoxs", "-f", mine, NULL };
		pid_t pid;
		int st = 0;
		if (posix_spawn(&pid, "/usr/bin/ssh-keygen", NULL, NULL, argv, environ) ||
		    waitpid(pid, &st, 0) != pid || st)
			fail("ssh-keygen failed");
		int lost = link(mine, key) && errno == EEXIST;
		if (!lost && rename(xasprintf("%s.pub", mine), xasprintf("%s.pub", key)))
			fail("%s: %s", key, strerror(errno));
		unlink(mine);
		unlink(xasprintf("%s.pub", mine));
	}
	if (!who)
		who = "root";
	char *text = xasprintf(
		"# Made by linoxs ssh, which writes it again: do not edit.\n"
		"# The connection is a pipe to a program on this Mac, not a network: there\n"
		"# is no host key to check.\n"
		"Host *" SUFFIX "\n"
		"\tUser %.*s\n"
		"\tIdentityFile \"%s\"\n"
		"\tIdentitiesOnly yes\n"
		"\tIdentityAgent none\n"
		"\tStrictHostKeyChecking no\n"
		"\tUserKnownHostsFile /dev/null\n"
		"\tLogLevel ERROR\n"
		"\tProxyCommand env LINOXS_HOME=%s %s ssh --stdio '%%n'\n",
		(int)strcspn(who, ":"), who, key, quoted(home()),
		quoted(xasprintf("%s/linoxs", exe_dir())));
	was = slurp(path);
	if (!was || strcmp(was, text))
		replace(path, text, 0600);
	return path;
}

/* sshd's SetEnv: what programs get from linoxs run. sshd would start them with
 * little more than HOME. Only the first SetEnv counts, so it is one line. */
static void set_env(struct buf *b, const struct list *l)
{
	int any = 0;

	for (int i = 0; i < l->n; i++) {
		const char *p = l->v[i];
		if (strchr(p, '\n') || !strncmp(p, "HOME=", 5) || !strncmp(p, "TERM=", 5))
			continue;
		puts_(b, any++ ? " \"" : "SetEnv \"");
		for (; *p; p++)
			puts_(b, *p == '"' ? "\\\"" : *p == '\\' ? "\\\\" : (char[]){ *p, 0 });
		puts_(b, "\"");
	}
	if (any)
		puts_(b, "\n");
}

/* One connection, for ssh's ProxyCommand */
static int serve(char *host)
{
	static const char script[] =
		"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin; d=$(command -v sshd) || {\n"
		"	echo \"linoxs: $1 has no SSH server: linoxs ssh $1 installs one\" >&2; exit 127; }\n"
		"umask 022; mkdir -p /run/sshd /run/linoxs || exit\n"
		/* Debian makes these when it installs sshd, others when it starts */
		"[ -s /etc/ssh/ssh_host_ed25519_key ] || ssh-keygen -q -A >/dev/null || exit\n"
		"cd /run/linoxs && printf '%s\\n' \"$2\" >key.$$ && mv key.$$ ssh_key &&\n"
		"	printf %s \"$3\" >conf.$$ && mv conf.$$ sshd_config || exit\n"
		"exec \"$d\" -i -f /run/linoxs/sshd_config";
	struct opts o = { 0 };
	struct buf conf = { 0 }, req = { 0 };
	struct list envv = { 0 };
	size_t n = strlen(host), s = strlen(SUFFIX);
	int started;

	if (n > s && !strcmp(host + n - s, SUFFIX))
		host[n - s] = 0;
	need(host);
	saved_options(host, &o);
	if (!access(file_of(host, "env"), F_OK))
		env_file(&envv, file_of(host, "env"));
	for (int i = 0; i < o.env.n; i++)
		env_set(&envv, o.env.v[i], "--env");
	set_env(&conf, &envv);
	puts_(&conf, "AuthorizedKeysFile /run/linoxs/ssh_key .ssh/authorized_keys\n"
		     "PermitRootLogin prohibit-password\nAllowTcpForwarding yes\n"
		     "UseDNS no\nLogLevel ERROR\nInclude /etc/ssh/sshd_config\n");
	put(&conf, "", 1);

	char *key = read_line(xasprintf("%s/ssh/key.pub", home()));
	if (!key)
		fail("no key in %s/ssh: linoxs ssh %s makes one", home(), host);
	char *argv[] = { "/bin/sh", "-c", (char *)script, "sh", host, key, conf.s };
	o.user = "0";
	o.entrypoint = NULL;
	o.with_person = 1;
	build_request(host, &o, 0, 7, argv, &req);
	int fd = reach(host, &o, &started);
	return attend(fd, &req, S_OPEN, SES_NO_LOGIN | gpu_flag(), 1);	/* sshd makes one */
}

/* Is ours included in the user's own config? TEXT: that config */
static int included(const char *text, const char *line)
{
	size_t n = strlen(line);

	for (const char *p = text; p && (p = strstr(p, line)); p += n)
		if ((p == text || p[-1] == '\n') && (!p[n] || p[n] == '\n'))
			return 1;
	return 0;
}

/* CONFIG's line in ~/.ssh/config: there, or with ADD made. It has to be the
 * first, as it would else belong to the Host above it. */
static int user_config(const char *config, int add)
{
	if (!getenv("HOME"))
		fail("HOME is not set");
	char *dir = xasprintf("%s/.ssh", getenv("HOME")), *path = xasprintf("%s/config", dir);
	char *line = xasprintf("Include \"%s\"", config), *real = realpath(path, NULL);
	char *text = slurp(path);
	struct stat st = { .st_mode = 0600 };

	if (included(text, line))
		return 1;
	if (!add)
		return 0;
	if (mkdir(dir, 0700) && errno != EEXIST)
		fail("%s: %s", dir, strerror(errno));
	if (real && stat(real, &st))
		fail("%s: %s", real, strerror(errno));
	/* through a link, as people keep such files elsewhere */
	replace(real ? real : path, xasprintf("%s\n%s%s", line, text && *text ? "\n" : "", text ? text : ""),
		st.st_mode & 0777);
	fprintf(stderr, "linoxs: added to %s: %s\n", path, line);
	return 1;
}

static void install(const char *name)
{
	static char *argv[] = { "/bin/sh", "-c",
		"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin\n"
		"command -v sshd >/dev/null && exit\n"
		"echo \"linoxs: installing an SSH server in $0\" >&2\n"
		"log=$(mktemp) && exec 3>&2 >\"$log\" 2>&1 || exit 1\n"
		"if command -v apt-get >/dev/null; then export DEBIAN_FRONTEND=noninteractive\n"
		"	apt-get update -qq && apt-get install -y -qq --no-install-recommends openssh-server\n"
		"elif command -v dnf >/dev/null; then dnf -q -y install openssh-server\n"
		"elif command -v apk >/dev/null; then apk add -q openssh-server openssh-sftp-server\n"
		"elif command -v zypper >/dev/null; then zypper -qn install openssh-server\n"
		"elif command -v pacman >/dev/null; then pacman -Sy --noconfirm openssh\n"
		"else echo 'linoxs: install OpenSSH'\"'\"'s server there, then try again' >&3; exit 1; fi\n"
		"command -v sshd || { cat \"$log\" >&3; exit 1; }; rm -f \"$log\"", NULL };
	struct opts o = { .user = "0", .workdir = "/" };
	static char *as_root[] = { "-u", "0", "-w", "/" };
	char *mark = file_of(name, "ssh");

	if (!access(mark, F_OK))
		return;
	argv[3] = (char *)name;
	if (env_run(name, &o, 4, as_root, 4, argv))
		fail("%s has no SSH server", name);
	close(open(mark, O_WRONLY | O_CREAT | O_CLOEXEC, 0644));
}

int env_ssh(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[0], "--stdio"))
		return serve(argv[1]);
	if (argc == 1 && !strcmp(argv[0], "--config")) {
		if (user_config(prepare(), 0))
			fprintf(stderr, "linoxs: ~/.ssh/config has it already\n");
		else
			user_config(prepare(), 1);
		return 0;
	}
	if (argc < 1 || argv[0][0] == '-')
		fail("usage: linoxs ssh NAME [SSH-OPTIONS] [COMMAND...], or linoxs ssh --config");

	char *name = argv[0];
	size_t n = strlen(name), s = strlen(SUFFIX);
	if (!env_exists(name) && n > s && !strcmp(name + n - s, SUFFIX))
		name[n - s] = 0;
	need(name);
	if (is_container(name))
		fail("%s is a container: linoxs exec -it %s sh", name, name);
	char *config = prepare();
	if (access(file_of(name, "ssh"), F_OK)) {
		install(name);
		if (!user_config(config, 0))
			fprintf(stderr, "linoxs: for editors, and ssh %s" SUFFIX " by itself: linoxs ssh --config\n"
				"linoxs: it adds one line to ~/.ssh/config\n", name);
	}
	char **a = calloc((size_t)argc + 4, sizeof(*a));
	if (!a)
		fail("out of memory");
	a[0] = "ssh";
	a[1] = "-F";
	a[2] = config;
	a[3] = xasprintf("%s" SUFFIX, name);
	memcpy(a + 4, argv + 1, (size_t)(argc - 1) * sizeof(*a));
	execv("/usr/bin/ssh", a);
	fail("/usr/bin/ssh: %s", strerror(errno));
}

// SPDX-License-Identifier: GPL-2.0
/*
 * --restart and starting at login (plan R.5), as docker's:
 *
 *   no               never (the default)
 *   on-failure[:N]   when its program ends with another status than 0; at
 *                    most N times
 *   always           whenever it ends, and when the user logs in
 *   unless-stopped   the same, but not at login after a linoxs stop
 *
 * Unless linoxs stop, kill or restart stopped it (envs/NAME/stopped), a
 * container whose program has ended starts again after a while: 100 ms,
 * twice as long each time, at most a minute; 100 ms again once it has run
 * for 10 s. The keeper leaves a process behind that waits that long, then
 * runs linoxs start (envs/NAME/restarts: count, wait, until when).
 *
 * An environment has no program of its own: for it, always and
 * unless-stopped mean that it starts at login and is kept running, and starts
 * again if its machine ended without being asked to.
 *
 * At login: `linoxs autostart on` puts a launchd agent in
 * ~/Library/LaunchAgents that runs `linoxs autostart run`.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.h"

char *file_of(const char *name, const char *file);	/* env.c */
int is_up(const char *name);
void saved_options(const char *name, struct opts *o);
void env_start_keep(const char *name, int nopts, char **optv);

static long long ms_now(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000LL + tv.tv_usec / 1000;
}

/* What --restart says, or fail; *MAX: on-failure's count, 0: no limit */
int restart_policy(const char *v, int *max)
{
	int m = 0;

	if (!v || !strcmp(v, "no"))
		return RESTART_NO;
	if (!strcmp(v, "always"))
		return RESTART_ALWAYS;
	if (!strcmp(v, "unless-stopped"))
		return RESTART_UNLESS_STOPPED;
	if (!strncmp(v, "on-failure", 10) && (!v[10] || v[10] == ':')) {
		if (v[10]) {
			char *e;
			long n = strtol(v + 11, &e, 10);
			if (e == v + 11 || *e || n < 0 || n > INT_MAX)
				fail("--restart %s: on-failure:N, N a number", v);
			m = (int)n;
		}
		if (max)
			*max = m;
		return RESTART_ON_FAILURE;
	}
	fail("--restart %s: no, on-failure[:N], always or unless-stopped", v);
}

const char *restart_name(int policy)
{
	return policy == RESTART_ALWAYS ? "always" : policy == RESTART_UNLESS_STOPPED ? "unless-stopped" :
	       policy == RESTART_ON_FAILURE ? "on-failure" : "no";
}

/* envs/NAME/restarts: COUNT WAIT_MS UNTIL_MS (until: it waits now) */
struct restarts { long long count, wait, until; };

static struct restarts restarts_of(const char *name)
{
	struct restarts r = { 0, 0, 0 };
	FILE *f = fopen(file_of(name, "restarts"), "r");

	if (f) {
		if (fscanf(f, "%lld %lld %lld", &r.count, &r.wait, &r.until) < 2)
			r = (struct restarts){ 0, 0, 0 };
		fclose(f);
	}
	return r;
}

static void restarts_put(const char *name, struct restarts r)
{
	char *path = file_of(name, "restarts"), *tmp = xasprintf("%s.new", path);
	FILE *f = fopen(tmp, "w");

	if (f && fprintf(f, "%lld %lld %lld\n", r.count, r.wait, r.until) > 0 && !fclose(f))
		rename(tmp, path);
}

int restart_count(const char *name)
{
	return (int)restarts_of(name).count;
}

/* Is it waiting to start again? */
int restart_waiting(const char *name)
{
	return restarts_of(name).until > ms_now();
}

/* linoxs stop, kill: ON. A start by hand: off, and counted afresh. */
void stopped_by_hand(const char *name, int on)
{
	if (on) {
		int fd = open(file_of(name, "stopped"), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
		if (fd >= 0)
			close(fd);
		return;
	}
	unlink(file_of(name, "stopped"));
	if (!getenv("LINOXS_RESTARTING"))
		unlink(file_of(name, "restarts"));
}

static int was_stopped(const char *name)
{
	return !access(file_of(name, "stopped"), F_OK);
}

/* The keeper, when NAME's machine has gone: start it again? STATUS: its main
 * program's; RAN: for how long, ms; ASKED: something asked it to end (for an
 * environment: a stop, or no program in it any more). */
void restart_after(const char *name, int container, int status, long long ran, int asked)
{
	struct opts o = { 0 };
	int max = 0;

	if (getenv("LINOXS_AUTO_RESTART") && !strcmp(getenv("LINOXS_AUTO_RESTART"), "0"))
		return;
	saved_options(name, &o);	/* now: update may have changed it */
	int p = restart_policy(o.restart, &max);
	if (p == RESTART_NO || o.rm || was_stopped(name))
		return;
	if (container ? p == RESTART_ON_FAILURE && !status : asked)
		return;
	struct restarts r = restarts_of(name);
	if (p == RESTART_ON_FAILURE && max && r.count >= max)
		return;
	r.wait = ran >= 10000 || !r.wait ? 100 : r.wait * 2 > 60000 ? 60000 : r.wait * 2;
	r.count++;
	r.until = ms_now() + r.wait;
	restarts_put(name, r);

	fflush(NULL);
	pid_t pid = fork();
	if (pid != 0)
		return;
	setsid();
	for (int fd = 3; fd < 1024; fd++)	/* the lock above all */
		close(fd);
	usleep((useconds_t)(r.wait * 1000));
	/* Not if it was stopped, removed or started meanwhile */
	if (was_stopped(name) || access(file_of(name, "options"), F_OK) || is_up(name))
		_exit(0);
	setenv("LINOXS_RESTARTING", "1", 1);
	char *self = xasprintf("%s/linoxs", exe_dir());
	execl(self, "linoxs", "start", name, (char *)NULL);
	_exit(127);
}

/* ---- at login ---- */

static void env_names(struct list *l)
{
	DIR *d = opendir(xasprintf("%s/envs", home()));
	struct dirent *e;

	while (d && (e = readdir(d)))
		if (e->d_name[0] != '.' && env_exists(e->d_name))
			add(l, strdup(e->d_name));
	if (d)
		closedir(d);
}

static const char *agents_dir(void)
{
	const char *d = getenv("LINOXS_LAUNCH_AGENTS");	/* tests */
	return d ? d : xasprintf("%s/Library/LaunchAgents", getenv("HOME") ? getenv("HOME") : "");
}

static const char *agent_label(void)
{
	return "org.linoxs.autostart";
}

static void xml_text(FILE *f, const char *s)
{
	for (; *s; s++)
		fputs(*s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : (char[]){ *s, 0 }, f);
}

static int launchctl(const char *a, const char *b, const char *c)
{
	if (getenv("LINOXS_LAUNCH_AGENTS"))
		return 0;		/* tests: the file only */
	pid_t pid = fork();
	if (!pid) {
		int null = open("/dev/null", O_WRONLY);
		dup2(null, 1);
		dup2(null, 2);
		execl("/bin/launchctl", "launchctl", a, b, c, (char *)NULL);
		_exit(127);
	}
	int st = 0;
	waitpid(pid, &st, 0);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

/* What starts at login: those that want it */
static int autostart_run(void)
{
	struct list names = { 0 };
	int bad = 0;

	env_names(&names);
	for (int i = 0; i < names.n; i++) {
		struct opts o = { 0 };
		const char *n = names.v[i];
		saved_options(n, &o);
		int p = restart_policy(o.restart, NULL);
		if ((p != RESTART_ALWAYS && p != RESTART_UNLESS_STOPPED) ||
		    (p == RESTART_UNLESS_STOPPED && was_stopped(n)) || is_up(n))
			continue;
		pid_t pid = fork();
		if (!pid) {
			setenv("LINOXS_RESTARTING", "1", 1);
			char *self = xasprintf("%s/linoxs", exe_dir());
			execl(self, "linoxs", "start", n, (char *)NULL);
			_exit(127);
		}
		int st = 0;
		waitpid(pid, &st, 0);
		if (!WIFEXITED(st) || WEXITSTATUS(st)) {
			fprintf(stderr, "linoxs: %s did not start\n", n);
			bad = 1;
		}
	}
	return bad;
}

int autostart(int argc, char **argv)
{
	const char *w = argc > 0 ? argv[0] : "";	/* the word after autostart */
	const char *path = xasprintf("%s/%s.plist", agents_dir(), agent_label());
	const char *domain = xasprintf("gui/%d", (int)getuid());

	if (!strcmp(w, "run") && argc == 1)
		return autostart_run();
	if (!strcmp(w, "on") && argc == 1) {
		char *self = xasprintf("%s/linoxs", exe_dir());
		mkdir(agents_dir(), 0755);
		char *tmp = xasprintf("%s.new", path);
		FILE *f = fopen(tmp, "w");
		if (!f)
			fail("%s: %s", tmp, strerror(errno));
		fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
			"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
			"\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
			"<plist version=\"1.0\">\n<dict>\n"
			"\t<key>Label</key>\n\t<string>%s</string>\n"
			"\t<key>ProgramArguments</key>\n\t<array>\n\t\t<string>", agent_label());
		xml_text(f, self);
		fprintf(f, "</string>\n\t\t<string>autostart</string>\n\t\t<string>run</string>\n\t</array>\n");
		fprintf(f, "\t<key>EnvironmentVariables</key>\n\t<dict>\n\t\t<key>LINOXS_HOME</key>\n\t\t<string>");
		xml_text(f, home());
		fprintf(f, "</string>\n\t</dict>\n"
			"\t<key>RunAtLoad</key>\n\t<true/>\n"
			"\t<key>ProcessType</key>\n\t<string>Background</string>\n"
			"\t<key>StandardErrorPath</key>\n\t<string>");
		xml_text(f, xasprintf("%s/autostart.log", home()));
		fprintf(f, "</string>\n</dict>\n</plist>\n");
		if (fclose(f) || rename(tmp, path))
			fail("%s: %s", path, strerror(errno));
		launchctl("bootout", domain, path);	/* an older one */
		if (launchctl("bootstrap", domain, path))
			fail("launchctl bootstrap %s %s failed", domain, path);
		printf("At login, linoxs starts the containers and environments with --restart always\n"
		       "or unless-stopped (%s)\n", path);
		return 0;
	}
	if (!strcmp(w, "off") && argc == 1) {
		launchctl("bootout", domain, path);
		if (unlink(path) && errno != ENOENT)
			fail("%s: %s", path, strerror(errno));
		puts("Nothing starts at login any more");
		return 0;
	}
	if ((!strcmp(w, "status") || !*w) && argc <= 1) {
		int on = !access(path, F_OK);
		struct list names = { 0 };
		printf("At login: %s\n", on ? "on" : "off (linoxs autostart on)");
		env_names(&names);
		for (int i = 0; i < names.n; i++) {
			struct opts o = { 0 };
			saved_options(names.v[i], &o);
			int p = restart_policy(o.restart, NULL);
			if (p != RESTART_NO)
				printf("  %-20s --restart %s%s\n", names.v[i], o.restart,
				       p == RESTART_UNLESS_STOPPED && was_stopped(names.v[i]) ? " (stopped)" : "");
		}
		return 0;
	}
	fail("usage: linoxs autostart [on|off|status]");
}

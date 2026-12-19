// SPDX-License-Identifier: GPL-2.0
/*
 * Settings of docker run's that init carries out: LINOXS_SET, a list of
 * NAME=VALUE that linoxs (cli/settings.c) has checked. Some are for the
 * machine, at its start; the others for each program, just before it starts.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "init.h"

#define PIDS "/sys/fs/cgroup/linoxs"

/* The value of setting S if it is NAME's. */
static const char *is(const char *s, const char *name)
{
	size_t n = strlen(name);

	return !strncmp(s, name, n) && s[n] == '=' ? s + n + 1 : NULL;
}

const char *setting(const char *name)
{
	const char *v = NULL;

	for (char **s = decode_list(getenv("LINOXS_SET")); *s; s++)
		if (is(*s, name))
			v = is(*s, name);
	return v;
}

static int put_file(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC), e = 0;

	if (fd < 0)
		return errno;
	if (write(fd, text, strlen(text)) < 0)
		e = errno;
	close(fd);
	return e;
}

/* /etc/resolv.conf: --dns, --dns-search, --dns-option */
void resolv_conf(char *out, size_t size)
{
	static const char *const what[][2] = {
		{ "dns", "nameserver" }, { "dns-search", "search" }, { "dns-option", "options" },
	};
	size_t n = 0;

	*out = 0;
	if (!setting("dns"))
		n = (size_t)snprintf(out, size, "nameserver 10.0.2.3\n");
	for (int k = 0; k < 3; k++) {
		int some = 0;
		for (char **s = decode_list(getenv("LINOXS_SET")); *s; s++) {
			const char *v = is(*s, what[k][0]);
			if (!v || n >= size)
				continue;
			/* each server has a line; the others share one */
			n += (size_t)snprintf(out + n, size - n, "%s%s %s",
				some && !k ? "\n" : "", some && k ? "" : what[k][1], v);
			some = 1;
		}
		if (some && n < size)
			n += (size_t)snprintf(out + n, size - n, "\n");
	}
}

/* At the machine's start, with the new root at /newroot, all mounted. */
void machine_settings(void)
{
	char path[512];
	const char *v;

	for (char **s = decode_list(getenv("LINOXS_SET")); *s; s++) {
		int e;
		char *name, *value;

		if (!(v = is(*s, "sysctl")))
			continue;
		name = strdup(v);
		value = strchr(name, '=');
		*value++ = 0;
		snprintf(path, sizeof(path), "/newroot/proc/sys/%s", name);
		for (char *p = path + strlen("/newroot/proc/sys/"); *p && !strchr(name, '/'); p++)
			if (*p == '.')
				*p = '/';
		if ((e = put_file(path, value)))
			die("--sysctl %s: %s", v, e == ENOENT ? "this kernel has no such setting" : strerror(e));
	}
	if ((v = setting("domainname")) && setdomainname(v, strlen(v)))
		die("--domainname %s: %s", v, strerror(errno));
	if ((v = setting("pids-limit"))) {
		int e = put_file("/newroot/sys/fs/cgroup/cgroup.subtree_control", "+pids");

		if (!e && mkdir("/newroot" PIDS, 0755))
			e = errno;
		if (!e)
			e = put_file("/newroot" PIDS "/pids.max", v);
		if (e)
			die("--pids-limit %s: %s", v, strerror(e));
	}
	if (setting("read-only") &&
	    mount(NULL, "/newroot", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL))
		die("--read-only: %s", strerror(errno));
}

static const char *limit(const char *v)
{
	static const struct { const char *name; int what; } limits[] = {
		{ "core", RLIMIT_CORE }, { "cpu", RLIMIT_CPU }, { "data", RLIMIT_DATA },
		{ "fsize", RLIMIT_FSIZE }, { "locks", RLIMIT_LOCKS }, { "memlock", RLIMIT_MEMLOCK },
		{ "msgqueue", RLIMIT_MSGQUEUE }, { "nice", RLIMIT_NICE }, { "nofile", RLIMIT_NOFILE },
		{ "nproc", RLIMIT_NPROC }, { "rss", RLIMIT_RSS }, { "rtprio", RLIMIT_RTPRIO },
		{ "rttime", RLIMIT_RTTIME }, { "sigpending", RLIMIT_SIGPENDING }, { "stack", RLIMIT_STACK },
	};
	const char *eq = strchr(v, '='), *colon = strchr(v, ':');
	struct rlimit r;	/* -1 is RLIM_INFINITY */

	r.rlim_cur = strtoull(eq + 1, NULL, 10);
	r.rlim_max = colon ? strtoull(colon + 1, NULL, 10) : r.rlim_cur;
	for (size_t i = 0; i < sizeof(limits) / sizeof(*limits); i++)
		if (strlen(limits[i].name) == (size_t)(eq - v) && !strncmp(v, limits[i].name, (size_t)(eq - v)))
			return setrlimit(limits[i].what, &r) ? strerror(errno) : NULL;
	return "no such limit";
}

/* --group-add: a number, or a name in the guest's /etc/group */
static int group_id(const char *v, gid_t *gid)
{
	char *end, line[1024];
	FILE *f;

	*gid = (gid_t)strtoul(v, &end, 10);
	if (*v && !*end)
		return 1;
	f = fopen("/etc/group", "re");		/* NAME:x:GID:MEMBERS */
	while (f && fgets(line, sizeof(line), f)) {
		char *p = strchr(line, ':'), *id = p ? strchr(p + 1, ':') : NULL;

		if (!id || strlen(v) != (size_t)(p - line) || strncmp(line, v, (size_t)(p - line)))
			continue;
		*gid = (gid_t)strtoul(id + 1, NULL, 10);
		fclose(f);
		return 1;
	}
	if (f)
		fclose(f);
	return 0;
}

/*
 * In the child that becomes the program, still root. Adds to GROUPS; returns
 * NULL or what is wrong. A capability that leaves the bounding set is gone
 * once the program is executed, also for root.
 */
const char *program_settings(gid_t *groups, int *ngroups, int max)
{
	static char err[200];

	if (setting("pids-limit") && put_file(PIDS "/cgroup.procs", "0"))
		return "--pids-limit: cannot enter the group";
	for (char **s = decode_list(getenv("LINOXS_SET")); *s; s++) {
		const char *v, *e = NULL;

		if ((v = is(*s, "ulimit")))
			e = limit(v);
		else if ((v = is(*s, "umask")))
			umask((mode_t)strtoul(v, NULL, 8));
		else if ((v = is(*s, "group-add")))
			e = *ngroups >= max ? "too many groups" :
			    group_id(v, &groups[*ngroups]) ? (++*ngroups, NULL) :
			    "no matching entry in the guest's /etc/group";
		else if ((v = is(*s, "dropped")))
			e = prctl(PR_CAPBSET_DROP, atol(v), 0, 0, 0) ? strerror(errno) : NULL;
		else if ((v = is(*s, "no-new-privileges")))
			e = prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ? strerror(errno) : NULL;
		if (e) {
			snprintf(err, sizeof(err), "--%.*s %s: %s", (int)strcspn(*s, "="), *s, v, e);
			return err;
		}
	}
	return NULL;
}

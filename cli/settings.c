// SPDX-License-Identifier: GPL-2.0
/*
 * Options of docker run's that the guest's init carries out
 * (guest/init/settings.c). Checked here, kept as NAME=VALUE in opts.set, and
 * passed on as LINOXS_SET.
 */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cli.h"

/* Linux's capabilities by number (capabilities(7)) */
static const char *const caps[] = {
	"CHOWN", "DAC_OVERRIDE", "DAC_READ_SEARCH", "FOWNER", "FSETID", "KILL", "SETGID",
	"SETUID", "SETPCAP", "LINUX_IMMUTABLE", "NET_BIND_SERVICE", "NET_BROADCAST",
	"NET_ADMIN", "NET_RAW", "IPC_LOCK", "IPC_OWNER", "SYS_MODULE", "SYS_RAWIO",
	"SYS_CHROOT", "SYS_PTRACE", "SYS_PACCT", "SYS_ADMIN", "SYS_BOOT", "SYS_NICE",
	"SYS_RESOURCE", "SYS_TIME", "SYS_TTY_CONFIG", "MKNOD", "LEASE", "AUDIT_WRITE",
	"AUDIT_CONTROL", "SETFCAP", "MAC_OVERRIDE", "MAC_ADMIN", "SYSLOG", "WAKE_ALARM",
	"BLOCK_SUSPEND", "AUDIT_READ", "PERFMON", "BPF", "CHECKPOINT_RESTORE",
};
#define N_CAPS ((int)(sizeof(caps) / sizeof(*caps)))
#define ALL N_CAPS

static int cap(const char *v)
{
	const char *n = strncasecmp(v, "CAP_", 4) ? v : v + 4;

	if (!strcasecmp(n, "ALL"))
		return ALL;
	for (int i = 0; i < N_CAPS; i++)
		if (!strcasecmp(n, caps[i]))
			return i;
	return -1;
}

/* A whole number from *S on, which moves behind it. */
static int whole(const char **s, int minus)
{
	const char *p = *s;

	if (minus && *p == '-')
		p++;
	size_t n = strspn(p, "0123456789");
	*s = p + n;
	return n > 0 && n < 19;
}

/* "64m", "1g", "1024", "16kb": bytes, as docker reads them; -1 if not so */
static long long bytes(const char *v)
{
	char *end;
	double d = strtod(v, &end);
	static const char units[] = "bkmgt";
	const char *u = *end ? strchr(units, *end | 0x20) : units;

	if (end == v || !(d > 0) || d > 1e15 || !u)
		return -1;
	if (*end && end[1] && (end[2] || (end[1] | 0x20) != 'b' || u == units))
		return -1;
	for (; u > units; u--)
		d *= 1024;
	return (long long)d;
}

void setting(struct opts *o, const char *name, const char *v)
{
	static const char *const limits[] = { "core", "cpu", "data", "fsize", "locks", "memlock",
		"msgqueue", "nice", "nofile", "nproc", "rss", "rtprio", "rttime", "sigpending", "stack" };
	const char *eq = strchr(v, '='), *p = v;

	if (!strcmp(name, "ulimit")) {
		size_t i, n = strcspn(v, "=");

		for (i = 0; i < sizeof(limits) / sizeof(*limits); i++)
			if (strlen(limits[i]) == n && !strncmp(limits[i], v, n))
				break;
		p = eq ? eq + 1 : v;
		if (!eq || i == sizeof(limits) / sizeof(*limits) || !whole(&p, 1) ||
		    (*p == ':' && (p++, !whole(&p, 1))) || *p)
			fail("--ulimit %s: want NAME=SOFT[:HARD], e.g. nofile=1024:4096", v);
	} else if (!strcmp(name, "sysctl")) {
		if (!eq || eq == v || strstr(v, "..") || *v == '/')
			fail("--sysctl %s: want NAME=VALUE", v);
	} else if (!strcmp(name, "cap-add") || !strcmp(name, "cap-drop")) {
		if (cap(v) < 0)
			fail("--%s %s: Linux has no such capability", name, v);
	} else if (!strcmp(name, "umask")) {
		if (!*v || strspn(v, "01234567") != strlen(v) || strlen(v) > 4)
			fail("--umask %s: want an octal number, e.g. 027", v);
	} else if (!strcmp(name, "pids-limit")) {
		if (!whole(&p, 1) || *p)
			fail("--pids-limit %s: want a number", v);
		if (atoll(v) <= 0)
			v = "max";
	} else if (!strcmp(name, "shm-size")) {
		long long n = bytes(v);

		if (n < 0)
			fail("--shm-size %s: want a size, e.g. 64m", v);
		v = xasprintf("%lld", n);
	} else if (!strcmp(name, "dns")) {
		struct in_addr a4;
		struct in6_addr a6;

		if (inet_pton(AF_INET, v, &a4) != 1 && inet_pton(AF_INET6, v, &a6) != 1)
			fail("--dns %s: not an IP address", v);
	} else if (!strcmp(name, "security-opt")) {
		/* There is no seccomp filter, AppArmor or SELinux to turn off. */
		if (!strcmp(v, "seccomp=unconfined") || !strcmp(v, "seccomp:unconfined") ||
		    !strcmp(v, "systempaths=unconfined") || !strncmp(v, "apparmor", 8) ||
		    !strncmp(v, "label", 5) || !strcmp(v, "no-new-privileges=false") ||
		    !strcmp(v, "no-new-privileges:false"))
			return;
		if (strcmp(v, "no-new-privileges") && strcmp(v, "no-new-privileges=true") &&
		    strcmp(v, "no-new-privileges:true"))
			fail("--security-opt %s: not supported", v);
		name = "security-opt";
		v = "no-new-privileges";
	} else if (strpbrk(v, "\n ") || !*v) {
		fail("--%s %s: one word is wanted", name, v);
	}
	add(&o->set, xasprintf("%s=%s", name, v));
}

/* LINOXS_SET on the kernel command line. Capabilities become the numbers of
 * those to take away, in docker's order: what is added wins. */
void put_settings(struct buf *cmd, const struct opts *o)
{
	char add_[N_CAPS + 1] = { 0 }, drop[N_CAPS + 1] = { 0 };
	struct list out = { 0 };

	for (int i = 0; i < o->set.n; i++) {
		const char *s = o->set.v[i];

		if (!strncmp(s, "cap-add=", 8))
			add_[cap(s + 8)] = 1;
		else if (!strncmp(s, "cap-drop=", 9))
			drop[cap(s + 9)] = 1;
		else if (!strncmp(s, "security-opt=", 13))
			add(&out, "no-new-privileges=1");
		else
			add(&out, s);
	}
	for (int i = 0; i < N_CAPS; i++)
		if (add_[ALL] ? drop[i] : (drop[ALL] || drop[i]) && !add_[i])
			add(&out, xasprintf("dropped=%d", i));
	put_list(cmd, "LINOXS_SET", &out);
}

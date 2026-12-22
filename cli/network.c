// SPDX-License-Identifier: GPL-2.0
/*
 * User-defined networks, as docker's (plan R.3): `network create NAME`, then
 * `--network NAME` for containers and environments, which reach each other
 * by name and alias.
 *
 * ~/.linoxs/networks/NAME/: `id` (64 hex digits, as docker's), `subnet`
 * (a.b.c.0/24, by default the first free 10.89.X.0/24), `members` (lines
 * "ADDR NAME [ALIAS...]") and `lock`. An address is a member's from when
 * it joins (create, run, network connect) until it leaves (rm, network
 * disconnect), so that it is the same at each start.
 *
 * Each member's machine has its address on eth0 beside 10.0.2.15 (init, from
 * LINOXS_NETS); its linoxs-net carries packets to the other members and
 * answers DNS questions for their names (net/networks.c).
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cli.h"
#include "env.h"

static char *net_dir(const char *net)
{
	return xasprintf("%s/networks/%s", home(), net);
}

int net_exists(const char *net)
{
	struct stat st;
	return good_name(net) && !stat(xasprintf("%s/subnet", net_dir(net)), &st);
}

static int net_lock(const char *net)
{
	int fd = open(xasprintf("%s/lock", net_dir(net)), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0 || flock(fd, LOCK_EX))
		fail("network %s: %s", net, strerror(errno));
	return fd;
}

/* Its members' lines */
static void members(const char *net, struct list *l)
{
	FILE *f = fopen(xasprintf("%s/members", net_dir(net)), "r");
	char line[1024];

	while (f && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		if (*line)
			add(l, strdup(line));
	}
	if (f)
		fclose(f);
}

static void members_put(const char *net, const struct list *l)
{
	char *path = xasprintf("%s/members", net_dir(net)), *tmp = xasprintf("%s.new", path);
	FILE *f = fopen(tmp, "w");

	for (int i = 0; f && i < l->n; i++)
		fprintf(f, "%s\n", l->v[i]);
	if (!f || fclose(f) || rename(tmp, path))
		fail("network %s: %s", net, strerror(errno));
}

/* LINE's second word is NAME */
static int line_of(const char *line, const char *name)
{
	const char *w = strchr(line, ' ');
	size_t n = strlen(name);
	return w && !strncmp(w + 1, name, n) && (!w[1 + n] || w[1 + n] == ' ');
}

static char *subnet_base(const char *net)
{
	char *s = read_line(xasprintf("%s/subnet", net_dir(net)));
	if (!s)
		fail("network %s not found", net);
	s[strcspn(s, "/")] = 0;
	*strrchr(s, '.') = 0;	/* "10.89.1" */
	return s;
}

/* NAME's address in NET; NULL if it is not a member */
const char *net_address(const char *net, const char *name)
{
	struct list l = { 0 };

	members(net, &l);
	for (int i = 0; i < l.n; i++)
		if (line_of(l.v[i], name))
			return strndup(l.v[i], strcspn(l.v[i], " "));
	return NULL;
}

/* NAME joins NET (if not in it already) with ALIASES, at IP if given; its
 * address */
const char *net_join(const char *net, const char *name, const struct list *aliases, const char *ip)
{
	if (!net_exists(net))
		fail("network %s not found", net);
	int l = net_lock(net);
	const char *a = net_address(net, name);
	if (a) {
		close(l);
		return a;
	}
	struct list m = { 0 };
	members(net, &m);
	char *base = subnet_base(net);
	if (ip) {	/* docker's --ip: one of the subnet's, free */
		size_t n = strlen(base);
		int h = atoi(ip + n + 1);
		if (strncmp(ip, base, n) || ip[n] != '.' || h < 2 || h > 254) {
			close(l);
			fail("--ip %s: not in network %s (%s.2 to %s.254)", ip, net, base, base);
		}
		for (int i = 0; i < m.n; i++)
			if (!strncmp(m.v[i], ip, strlen(ip)) && m.v[i][strlen(ip)] == ' ') {
				close(l);
				fail("--ip %s: in use in network %s", ip, net);
			}
		a = xasprintf("%s.%d", base, h);
	}
	for (int h = 2; h < 255 && !a; h++) {
		char *try = xasprintf("%s.%d", base, h);
		int used = 0;
		for (int i = 0; i < m.n && !used; i++)
			used = !strncmp(m.v[i], try, strlen(try)) && m.v[i][strlen(try)] == ' ';
		if (!used)
			a = try;
	}
	if (!a)
		fail("network %s is full (253 members)", net);
	struct buf line = { 0 };
	puts_(&line, xasprintf("%s %s", a, name));
	for (int i = 0; aliases && i < aliases->n; i++)
		if (strcmp(aliases->v[i], name))
			puts_(&line, xasprintf(" %s", aliases->v[i]));
	add(&m, line.s);
	members_put(net, &m);
	close(l);
	return a;
}

static void net_names(struct list *l)
{
	DIR *d = opendir(xasprintf("%s/networks", home()));
	struct dirent *e;

	while (d && (e = readdir(d)))
		if (e->d_name[0] != '.' && net_exists(e->d_name))
			add(l, strdup(e->d_name));
	if (d)
		closedir(d);
}

/* NAME leaves NET (all of them if NET is NULL); TO: or takes this name */
static void net_change(const char *net, const char *name, const char *to)
{
	struct list nets = { 0 };

	if (net)
		add(&nets, net);
	else
		net_names(&nets);
	for (int k = 0; k < nets.n; k++) {
		int l = net_lock(nets.v[k]), changed = 0;
		struct list m = { 0 }, keep = { 0 };
		members(nets.v[k], &m);
		for (int i = 0; i < m.n; i++) {
			if (!line_of(m.v[i], name)) {
				add(&keep, m.v[i]);
				continue;
			}
			changed = 1;
			if (to) {
				const char *rest = strchr(m.v[i], ' ') + 1 + strlen(name);
				add(&keep, xasprintf("%.*s %s%s", (int)strcspn(m.v[i], " "), m.v[i], to, rest));
			}
		}
		if (changed)
			members_put(nets.v[k], &keep);
		close(l);
	}
}

void net_forget(const char *name) { net_change(NULL, name, NULL); }
void net_renamed(const char *name, const char *to) { net_change(NULL, name, to); }

/*
 * At a start: the kernel's LINOXS_NETS, and LINOXS_NET_JOIN for boot(), which
 * gives linoxs-net its --network words. NAME NULL: a throwaway run, which
 * joins under a name of its own and leaves when its linoxs-net ends.
 */
void net_start_words(const char *name, const struct opts *o, struct buf *cmd)
{
	struct buf ips = { 0 }, join = { 0 };
	char *temp = NULL;

	if (!o->networks.n)
		return;
	if (o->no_net)
		fail("--network %s and --no-net or --network none say different things", o->networks.v[0]);
	if (!name)
		name = temp = xasprintf("run-%d-%ld", (int)getpid(), (long)time(NULL));
	for (int i = 0; i < o->networks.n; i++) {
		const char *a = net_join(o->networks.v[i], name, &o->net_aliases, o->ip);
		puts_(&ips, xasprintf("%s%s", ips.len ? "," : "", a));
		puts_(&join, xasprintf("%s%s:%s%s", join.len ? "\n" : "", net_dir(o->networks.v[i]), a, temp ? ":drop" : ""));
	}
	puts_(cmd, xasprintf(" LINOXS_NETS=%s", ips.s));
	setenv("LINOXS_NET_JOIN", join.s, 1);
}

/*
 * --link NAME[:ALIAS], docker's older way: names for another container's
 * address. Here a container is a machine of its own, so it is found on a
 * network both are on; into HOSTS as --add-host entries.
 */
void net_links(const struct opts *o, struct list *hosts)
{
	for (int i = 0; i < o->links.n; i++) {
		const char *l = o->links.v[i], *colon = strchr(l, ':');
		char *who = colon ? strndup(l, (size_t)(colon - l)) : strdup(l);
		const char *a = NULL;

		if (!env_exists(who))
			fail("--link %s: no such container: %s", l, who);
		for (int k = 0; k < o->networks.n && !a; k++)
			a = net_address(o->networks.v[k], who);
		if (!a)
			fail("--link %s: %s is on no network of this one's; put both on one "
			     "(linoxs network create NET, then --network NET), where they also find each other by name", l, who);
		add(hosts, xasprintf("%s:%s", who, a));
		if (colon && colon[1])
			add(hosts, xasprintf("%s:%s", colon + 1, a));
	}
}

/* Checked at create and run: every network there */
void net_check(const struct opts *o)
{
	if (o->ip && o->networks.n != 1)
		fail("--ip %s: with one --network NAME, whose address it is", o->ip);
	for (int i = 0; i < o->networks.n; i++)
		if (!net_exists(o->networks.v[i]))
			fail("network %s not found", o->networks.v[i]);
	if (o->networks.n && o->no_net)
		fail("--network %s and --no-net or --network none say different things", o->networks.v[0]);
}

/* ---- the command ---- */

static const char *net_id(const char *net)
{
	char *id = read_line(xasprintf("%s/id", net_dir(net)));
	return id ? id : "";
}

static int running_members(const char *net, struct list *who)
{
	struct list m = { 0 };

	members(net, &m);
	for (int i = 0; i < m.n; i++) {
		char *n = strdup(strchr(m.v[i], ' ') ? strchr(m.v[i], ' ') + 1 : "");
		n[strcspn(n, " ")] = 0;
		if (*n && env_exists(n) && is_up(n))
			add(who, n);
	}
	return who->n;
}

static int create(int argc, char **argv)
{
	const char *subnet = NULL, *driver = "bridge", *name = NULL;
	struct list ignored = { 0 };
	const struct word_opt t[] = { { "subnet", 0, 0, &subnet, 0 }, { "driver", 'd', 0, &driver, 0 },
		{ "label", 0, 0, 0, &ignored }, { 0 } };
	const char *use = "network create [--subnet A.B.C.0/24] NAME";
	struct list w = word_options(argc, argv, t, use);

	if (w.n != 1)
		fail("usage: linoxs %s", use);
	name = w.v[0];
	if (strcmp(driver, "bridge"))
		fail("--driver %s: only bridge networks here", driver);
	if (!good_name(name) || !strcmp(name, "bridge") || !strcmp(name, "none") || !strcmp(name, "host") ||
	    !strcmp(name, "default"))
		fail("%s: not a name for a network", name);
	if (net_exists(name))
		fail("network with name %s already exists", name);
	struct list nets = { 0 };
	net_names(&nets);
	char base[32] = "";
	if (subnet) {
		unsigned a, b, c, d, len;
		if (sscanf(subnet, "%u.%u.%u.%u/%u", &a, &b, &c, &d, &len) != 5 || a > 255 || b > 255 || c > 255 ||
		    d || len != 24)
			fail("--subnet %s: an IPv4 A.B.C.0/24 here", subnet);
		if ((a == 10 && b == 0 && c == 2) || a == 127)
			fail("--subnet %s: that one is taken by each machine's own network", subnet);
		snprintf(base, sizeof(base), "%u.%u.%u", a, b, c);
	}
	for (int x = 1; x < 255 && !*base; x++) {
		char try[32];
		int used = 0;
		snprintf(try, sizeof(try), "10.89.%d", x);
		for (int i = 0; i < nets.n && !used; i++)
			used = !strcmp(subnet_base(nets.v[i]), try);
		if (!used)
			strcpy(base, try);
	}
	for (int i = 0; i < nets.n; i++)
		if (!strcmp(subnet_base(nets.v[i]), base))
			fail("--subnet %s.0/24: network %s has it", base, nets.v[i]);
	mkdir(xasprintf("%s/networks", home()), 0700);
	char *dir = net_dir(name), *tmp = xasprintf("%s/networks/.new-%d", home(), (int)getpid());
	if (mkdir(tmp, 0700))
		fail("%s: %s", tmp, strerror(errno));
	unsigned char raw[32];
	char id[65];
	arc4random_buf(raw, sizeof(raw));
	for (int i = 0; i < 32; i++)
		snprintf(id + 2 * i, 3, "%02x", raw[i]);
	FILE *f = fopen(xasprintf("%s/id", tmp), "w"), *s = fopen(xasprintf("%s/subnet", tmp), "w");
	if (!f || !s || fprintf(f, "%s\n%lld\n", id, (long long)time(NULL)) < 0 || fprintf(s, "%s.0/24\n", base) < 0 ||
	    fclose(f) || fclose(s) || rename(tmp, dir))
		fail("%s: %s", dir, strerror(errno));
	puts(id);
	return 0;
}

static int ls(int argc, char **argv)
{
	int quiet = 0;
	const char *format = NULL;
	const struct word_opt t[] = { { "quiet", 'q', &quiet, 0, 0 }, { "format", 0, 0, &format, 0 }, { 0 } };
	struct list nets = { 0 };

	if (word_options(argc, argv, t, "network ls [-q] [--format FORMAT]").n)
		fail("usage: linoxs network ls [-q] [--format FORMAT]");
	add(&nets, "bridge");
	add(&nets, "none");
	net_names(&nets);
	if (!quiet && !format)
		printf("%-14s %-20s %-8s %s\n", "NETWORK ID", "NAME", "DRIVER", "SCOPE");
	for (int i = 0; i < nets.n; i++) {
		const char *n = nets.v[i], *id = !strcmp(n, "bridge") ? "6c696e6f7873" : !strcmp(n, "none") ? "6e6f6e650000" : net_id(n);
		const char *driver = strcmp(n, "none") ? "bridge" : "null";
		if (quiet) {
			printf("%.12s\n", id);
		} else if (format) {
			struct buf b = { 0 };
			for (const char *p = format; *p; p++) {
				const char *v = NULL;
				size_t k = 0;
				if (!strncmp(p, "{{.ID}}", 7)) v = id, k = 7;
				else if (!strncmp(p, "{{.Name}}", 9)) v = n, k = 9;
				else if (!strncmp(p, "{{.Driver}}", 11)) v = driver, k = 11;
				else if (!strncmp(p, "{{.Scope}}", 10)) v = "local", k = 10;
				if (v) {
					puts_(&b, v);
					p += k - 1;
				} else if (*p == '\\' && p[1] == 't') {
					puts_(&b, "\t");
					p++;
				} else {
					put(&b, p, 1);
				}
			}
			puts_(&b, "");
			puts(b.s);
		} else {
			printf("%-14.12s %-20s %-8s %s\n", id, n, driver, "local");
		}
	}
	return 0;
}

static int rm(int argc, char **argv)
{
	struct list w = word_options(argc, argv, NULL, "network rm NAME..."), who = { 0 };
	int bad = 0;

	if (!w.n)
		fail("usage: linoxs network rm NAME...");
	for (int i = 0; i < w.n; i++) {
		const char *n = w.v[i];
		if (!strcmp(n, "bridge") || !strcmp(n, "none")) {
			fprintf(stderr, "linoxs: %s is a network of linoxs's own: it cannot be removed\n", n);
			bad = 1;
		} else if (!net_exists(n)) {
			fprintf(stderr, "linoxs: network %s not found\n", n);
			bad = 1;
		} else if (running_members(n, &who)) {
			fprintf(stderr, "linoxs: network %s has active endpoints (%s running)\n", n, who.v[0]);
			bad = 1;
		} else {
			char *dir = net_dir(n), *old = xasprintf("%s/networks/.old-%d", home(), (int)getpid());
			const char *files[] = { "id", "subnet", "members", "lock", "members.new", NULL };
			if (rename(dir, old))
				fail("%s: %s", dir, strerror(errno));
			for (int k = 0; files[k]; k++)
				unlink(xasprintf("%s/%s", old, files[k]));
			DIR *d = opendir(old);		/* sockets of machines that were killed */
			struct dirent *e;
			while (d && (e = readdir(d)))
				if (e->d_name[0] != '.')
					unlink(xasprintf("%s/%s", old, e->d_name));
			if (d)
				closedir(d);
			if (rmdir(old))
				fail("%s: %s", old, strerror(errno));
			puts(n);
		}
	}
	return bad;
}

static int prune(int argc, char **argv)
{
	int force = 0;
	const struct word_opt t[] = { { "force", 'f', &force, 0, 0 }, { 0 } };
	struct list nets = { 0 };

	if (word_options(argc, argv, t, "network prune [-f]").n)
		fail("usage: linoxs network prune [-f]");
	net_names(&nets);
	int any = 0;
	for (int i = 0; i < nets.n; i++) {
		struct list m = { 0 };
		members(nets.v[i], &m);
		if (m.n)
			continue;
		char *args[] = { (char *)nets.v[i], NULL };
		if (!any++)
			puts("Deleted Networks:");
		rm(1, args);
	}
	return 0;
}

static int connect_(int argc, char **argv, int join)
{
	struct list aliases = { 0 };
	int force = 0;
	const char *ip = NULL;
	const struct word_opt t[] = { { "alias", 0, 0, 0, &aliases }, { "ip", 0, 0, &ip, 0 },
		{ "force", 'f', &force, 0, 0 }, { 0 } };
	const char *use = join ? "network connect [--alias NAME] [--ip ADDRESS] NETWORK CONTAINER" :
				 "network disconnect NETWORK CONTAINER";
	struct list w = word_options(argc, argv, join ? t : t + 2, use);

	if (w.n != 2)
		fail("usage: linoxs %s", use);
	const char *net = w.v[0], *name = w.v[1];
	if (!net_exists(net))
		fail("network %s not found", net);
	if (!env_exists(name))
		fail("no such container: %s", name);
	struct opts o = { 0 };
	saved_options(name, &o);
	int has = 0;
	for (int i = 0; i < o.networks.n; i++)
		has |= !strcmp(o.networks.v[i], net);
	if (join) {
		if (o.no_net)
			fail("%s has no network (--network none)", name);
		net_join(net, name, &aliases, ip);
		if (!has) {
			FILE *f = fopen(file_of(name, "options"), "a");
			if (!f || fprintf(f, "--network\n%s\n", net) < 0 || fclose(f))
				fail("%s: %s", name, strerror(errno));
		}
	} else {
		if (!has && !net_address(net, name))
			fail("container %s is not connected to network %s", name, net);
		net_change(net, name, NULL);
		/* its options without this --network */
		FILE *f = fopen(file_of(name, "options"), "r");
		struct list words = { 0 };
		char line[4096];
		while (f && fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\n")] = 0;
			add(&words, strdup(line));
		}
		if (f)
			fclose(f);
		char *tmp = xasprintf("%s.new", file_of(name, "options"));
		FILE *o2 = fopen(tmp, "w");
		for (int i = 0; o2 && i < words.n; i++) {
			if ((!strcmp(words.v[i], "--network") || !strcmp(words.v[i], "--net")) && i + 1 < words.n &&
			    !strcmp(words.v[i + 1], net)) {
				i++;
				continue;
			}
			if ((!strncmp(words.v[i], "--network=", 10) && !strcmp(words.v[i] + 10, net)) ||
			    (!strncmp(words.v[i], "--net=", 6) && !strcmp(words.v[i] + 6, net)))
				continue;
			fprintf(o2, "%s\n", words.v[i]);
		}
		if (!o2 || fclose(o2) || rename(tmp, file_of(name, "options")))
			fail("%s: %s", name, strerror(errno));
	}
	if (is_up(name))
		fprintf(stderr, "linoxs: %s is running: from its next start\n", name);
	return 0;
}

static int inspect_(int argc, char **argv)
{
	const char *format = NULL;
	const struct word_opt t[] = { { "format", 'f', 0, &format, 0 }, { 0 } };
	struct list w = word_options(argc, argv, t, "network inspect NAME...");
	int bad = 0;

	if (!w.n)
		fail("usage: linoxs network inspect NAME...");
	if (format)
		fail("network inspect --format: not here; use linoxs network inspect NAME | jq");
	printf("[");
	for (int i = 0; i < w.n; i++) {
		const char *n = w.v[i];
		if (!net_exists(n)) {
			fprintf(stderr, "linoxs: network %s not found\n", n);
			bad = 1;
			continue;
		}
		char *id = read_line(xasprintf("%s/id", net_dir(n)));
		char *sub = read_line(xasprintf("%s/subnet", net_dir(n)));
		struct list m = { 0 };
		members(n, &m);
		printf("%s\n    {\n        \"Name\": \"%s\",\n        \"Id\": \"%s\",\n        \"Scope\": \"local\",\n"
		       "        \"Driver\": \"bridge\",\n        \"EnableIPv6\": false,\n"
		       "        \"IPAM\": {\n            \"Driver\": \"default\",\n            \"Config\": [\n"
		       "                {\n                    \"Subnet\": \"%s\"\n                }\n            ]\n        },\n"
		       "        \"Internal\": false,\n        \"Containers\": {",
		       i ? "," : "", n, id ? id : "", sub ? sub : "");
		for (int k = 0; k < m.n; k++) {
			char *line = strdup(m.v[k]), *addr = strtok(line, " "), *who = strtok(NULL, " "), *a;
			char *cid = who && env_exists(who) ? read_line(file_of(who, "id")) : NULL;
			printf("%s\n            \"%s\": {\n                \"Name\": \"%s\",\n"
			       "                \"IPv4Address\": \"%s/24\",\n                \"Aliases\": [",
			       k ? "," : "", cid ? cid : who ? who : "", who ? who : "", addr);
			int first = 1;
			while ((a = strtok(NULL, " ")))
				printf("%s\"%s\"", first ? "" : ", ", a), first = 0;
			printf("]\n            }");
		}
		printf("%s},\n        \"Labels\": {}\n    }", m.n ? "\n        " : "");
	}
	printf("\n]\n");
	return bad;
}

int network_cmd(int argc, char **argv)
{
	fail_status = 1;
	const char *w = argc ? argv[0] : "";
	if (!strcmp(w, "create"))
		return create(argc - 1, argv + 1);
	if (!strcmp(w, "ls") || !strcmp(w, "list"))
		return ls(argc - 1, argv + 1);
	if (!strcmp(w, "rm") || !strcmp(w, "remove"))
		return rm(argc - 1, argv + 1);
	if (!strcmp(w, "prune"))
		return prune(argc - 1, argv + 1);
	if (!strcmp(w, "connect"))
		return connect_(argc - 1, argv + 1, 1);
	if (!strcmp(w, "disconnect"))
		return connect_(argc - 1, argv + 1, 0);
	if (!strcmp(w, "inspect"))
		return inspect_(argc - 1, argv + 1);
	fail("usage: linoxs network create [--subnet A.B.C.0/24] NAME | ls | rm NAME... | inspect NAME... |\n"
	     "       connect [--alias NAME] NETWORK CONTAINER | disconnect NETWORK CONTAINER | prune");
}

// SPDX-License-Identifier: GPL-2.0
/*
 * The options of linoxs run, which are docker run's where both have them
 * (decision 0006 lists the differences): their forms (--name=value, -it,
 * -p8080:80), and what -v, --mount, --tmpfs and -p may say.
 */
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cli.h"

enum {
	O_VOLUME = 1, O_ENV, O_ENV_FILE, O_WORKDIR, O_USER, O_ENTRYPOINT,
	O_PUBLISH, O_IMAGE, O_DISK, O_ROOT, O_MEM, O_CPUS, O_SIZE, O_MOUNT,
	O_TMPFS, O_NETWORK, O_HOSTNAME, O_ADD_HOST, O_PLATFORM, O_PULL,
	O_RESTART, O_SETTING, O_IGNORED_VALUE, O_NAME, O_CIDFILE,
	O_STOP_SIGNAL, O_STOP_TIMEOUT, O_LABEL, O_HEALTH, O_EXPOSE,
	O_LABEL_FILE, O_VOLUMES_FROM, O_CPU_QUOTA, O_CPU_PERIOD, O_DETACH_KEYS, O_NET_ALIAS,
	O_IP, O_LINK, O_MAC_ADDRESS, O_EMULATE, O_LOG_DRIVER, O_LOG_OPT, O_ATTACH, O_NO_V6,
	O_FLAGS,		/* from here on: without a value */
	O_NO_NET, O_NO_CWD, O_RM, O_DEBUG, O_HELP, O_IGNORED, O_DETACH, O_READ_ONLY, O_SIG_PROXY,
	O_INTERACTIVE, O_TTY, O_NO_HEALTH, O_PUBLISH_ALL, O_MAC_FILES, O_NO_MAC_FILES,
};

static const struct {
	const char *name;
	char letter;
	int what;
} table[] = {
	{ "volume", 'v', O_VOLUME }, { "env", 'e', O_ENV },
	{ "env-file", 0, O_ENV_FILE }, { "workdir", 'w', O_WORKDIR },
	{ "user", 'u', O_USER }, { "entrypoint", 0, O_ENTRYPOINT },
	{ "publish", 'p', O_PUBLISH }, { "image", 0, O_IMAGE },
	{ "disk", 0, O_DISK },		/* linoxs-image: a writable /dev/ubda */
	{ "root", 0, O_ROOT }, { "mem", 'm', O_MEM }, { "memory", 0, O_MEM },
	{ "cpus", 0, O_CPUS }, { "size", 0, O_SIZE }, { "mount", 0, O_MOUNT },
	{ "tmpfs", 0, O_TMPFS }, { "network", 0, O_NETWORK },
	{ "net", 0, O_NETWORK }, { "hostname", 'h', O_HOSTNAME },
	{ "network-alias", 0, O_NET_ALIAS }, { "net-alias", 0, O_NET_ALIAS },
	{ "add-host", 0, O_ADD_HOST }, { "platform", 0, O_PLATFORM },
	{ "ip", 0, O_IP }, { "link", 0, O_LINK }, { "mac-address", 0, O_MAC_ADDRESS }, { "emulate", 0, O_EMULATE },
	{ "ip6", 0, O_NO_V6 }, { "link-local-ip", 0, O_NO_V6 },
	{ "log-driver", 0, O_LOG_DRIVER }, { "log-opt", 0, O_LOG_OPT }, { "attach", 'a', O_ATTACH },
	{ "pull", 0, O_PULL }, { "restart", 0, O_RESTART },
	{ "no-net", 0, O_NO_NET }, { "no-cwd", 0, O_NO_CWD },
	{ "rm", 0, O_RM }, { "debug", 0, O_DEBUG }, { "help", 0, O_HELP },
	{ "detach", 'd', O_DETACH },
	/* These two matter to containers and exec. For run, stdin is always
	 * passed on, and a terminal is one when ours is. */
	{ "interactive", 'i', O_INTERACTIVE }, { "tty", 't', O_TTY },
	{ "name", 0, O_NAME }, { "cidfile", 0, O_CIDFILE },
	{ "stop-signal", 0, O_STOP_SIGNAL }, { "stop-timeout", 0, O_STOP_TIMEOUT },
	/* Already so here: init reaps, and the program is alone in its
	 * machine, with all its rights. */
	{ "init", 0, O_IGNORED }, { "privileged", 0, O_IGNORED },
	{ "quiet", 'q', O_IGNORED },
	{ "sig-proxy", 0, O_SIG_PROXY },
	{ "cap-add", 0, O_SETTING }, { "cap-drop", 0, O_SETTING },
	{ "dns", 0, O_SETTING }, { "dns-option", 0, O_SETTING },
	{ "dns-opt", 0, O_SETTING }, { "dns-search", 0, O_SETTING },
	{ "domainname", 0, O_SETTING }, { "group-add", 0, O_SETTING },
	{ "pids-limit", 0, O_SETTING }, { "security-opt", 0, O_SETTING },
	{ "shm-size", 0, O_SETTING }, { "sysctl", 0, O_SETTING },
	{ "ulimit", 0, O_SETTING }, { "umask", 0, O_SETTING },
	{ "read-only", 0, O_READ_ONLY },
	{ "label", 'l', O_LABEL }, { "label-file", 0, O_LABEL_FILE },
	{ "volumes-from", 0, O_VOLUMES_FROM }, { "detach-keys", 0, O_DETACH_KEYS },
	{ "cpu-quota", 0, O_CPU_QUOTA }, { "cpu-period", 0, O_CPU_PERIOD },
	{ "expose", 0, O_EXPOSE }, { "publish-all", 'P', O_PUBLISH_ALL },
	{ "health-cmd", 0, O_HEALTH }, { "health-interval", 0, O_HEALTH },
	{ "health-retries", 0, O_HEALTH }, { "health-start-interval", 0, O_HEALTH },
	{ "health-start-period", 0, O_HEALTH }, { "health-timeout", 0, O_HEALTH },
	{ "no-healthcheck", 0, O_NO_HEALTH },
	/* linoxs's own: the Mac's home folder and drives (decision 0024) */
	{ "mac-files", 0, O_MAC_FILES }, { "no-mac-files", 0, O_NO_MAC_FILES },
};
#define N_TABLE (sizeof(table) / sizeof(*table))

static void mount_option(struct opts *o, const char *spec);

static void set(struct opts *o, int k, const char *v)
{
	switch (table[k].what) {
	case O_VOLUME: add(&o->vols, v); break;
	case O_LABEL: add(&o->labels, v); break;
	case O_LABEL_FILE: add(&o->label_files, v); break;
	case O_VOLUMES_FROM: add(&o->vols_from, v); break;
	case O_DETACH_KEYS: check_detach_keys(v); detach_with = v; break;
	case O_CPU_QUOTA: o->cpu_quota = v; break;
	case O_CPU_PERIOD: o->cpu_period = v; break;
	case O_EXPOSE: add(&o->expose, v); break;
	case O_PUBLISH_ALL: o->publish_all = 1; break;
	case O_HEALTH: case O_NO_HEALTH: health_option(o, table[k].name, v ? v : ""); break;
	case O_ENV: add(&o->env, v); break;
	case O_ENV_FILE: add(&o->env_files, v); break;
	case O_WORKDIR: o->workdir = v; break;
	case O_USER: o->user = v; break;
	case O_ENTRYPOINT: o->entrypoint = v; break;
	case O_PUBLISH: add(&o->ports, v); break;
	case O_IMAGE: o->image = v; break;
	case O_DISK: o->disk = v; break;
	case O_ROOT: o->root = v; break;
	case O_MEM: o->mem = v; break;
	case O_CPUS: o->cpus = v; break;
	case O_SIZE: o->size = v; break;
	case O_MOUNT: mount_option(o, v); break;
	case O_TMPFS: add(&o->vols, xasprintf("tmpfs:%s", v)); break;
	case O_HOSTNAME: o->hostname = v; break;
	case O_ADD_HOST:
		if (!strpbrk(v, ":=") || !strpbrk(v, ":=")[1])
			fail("--add-host %s: want NAME:ADDRESS", v);
		add(&o->hosts, v);
		break;
	case O_NETWORK:
		if (!strcmp(v, "none"))
			o->no_net = 1;
		else if (!strcmp(v, "host") || !strncmp(v, "container:", 10))
			fail("--network %s: each container is a machine of its own; none, the default one, "
			     "or a network of linoxs network create", v);
		else if (strcmp(v, "bridge") && strcmp(v, "default"))
			add(&o->networks, v);	/* checked where it is used */
		break;
	case O_NET_ALIAS:
		add(&o->net_aliases, v);
		break;
	case O_IP: {
		unsigned a, b, c, d;
		char end;
		if (sscanf(v, "%u.%u.%u.%u%c", &a, &b, &c, &d, &end) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
			fail("--ip %s: want an IPv4 address", v);
		o->ip = v;
		break;
	}
	case O_NO_V6:
		fail("--%s: networks here are IPv4 only (decision 0020)", table[k].name);
	case O_LINK:
		if (!*v || *v == ':')
			fail("--link %s: want NAME or NAME:ALIAS", v);
		add(&o->links, v);
		break;
	case O_MAC_ADDRESS: {
		unsigned m[6];
		char end;
		if (sscanf(v, "%2x:%2x:%2x:%2x:%2x:%2x%c", m, m + 1, m + 2, m + 3, m + 4, m + 5, &end) != 6)
			fail("--mac-address %s: want six bytes, 02:42:ac:11:00:02", v);
		if (m[0] & 1)
			fail("--mac-address %s: that is a group address, not one machine's", v);
		o->mac_address = v;
		break;
	}
	case O_LOG_DRIVER:
		if (strcmp(v, "json-file") && strcmp(v, "local") && strcmp(v, "none"))
			fail("--log-driver %s: output is kept in a file of linoxs's own (json-file, local) or not at all (none)", v);
		o->log_driver = v;
		break;
	case O_LOG_OPT:
		if (strncmp(v, "max-size=", 9) && strncmp(v, "max-file=", 9) && strncmp(v, "compress=", 9))
			fail("--log-opt %s: max-size and max-file are what linoxs keeps to", v);
		if (!strncmp(v, "max-size=", 9) && log_size(v + 9) <= 0)
			fail("--log-opt %s: want a size, such as 10m", v);
		if (!strncmp(v, "max-file=", 9) && atoi(v + 9) < 1)
			fail("--log-opt %s: want 1 or more", v);
		add(&o->log_opts, v);
		break;
	case O_ATTACH:
		if (!strcasecmp(v, "stdin"))
			o->attach |= 1;
		else if (!strcasecmp(v, "stdout"))
			o->attach |= 2;
		else if (!strcasecmp(v, "stderr"))
			o->attach |= 4;
		else
			fail("--attach %s: want stdin, stdout or stderr", v);
		break;
	case O_PLATFORM:
		if (!strcmp(v, "linux/amd64") || !strcmp(v, "linux/x86_64") || !strcmp(v, "linux/amd64/v1") ||
		    !strcmp(v, "linux/amd64/v2"))
			o->platform = "linux/amd64";	/* under QEMU, for compatibility (decision 0022) */
		else if (strcmp(v, "linux/arm64") && strcmp(v, "linux/arm64/v8") && strcmp(v, "linux/aarch64") &&
			 strcmp(v, "linux"))
			fail("--platform %s: linux/arm64, or linux/amd64 under emulation", v);
		else
			o->platform = NULL;
		break;
	case O_EMULATE:
		if (strcmp(v, "amd64"))
			fail("--emulate %s: only amd64", v);
		o->emulate = "amd64";
		break;
	case O_PULL:
		if (strcmp(v, "missing"))
			fail("--pull %s: use linoxs pull IMAGE to fetch an image again", v);
		break;
	case O_RESTART:
		restart_policy(v, NULL);	/* or fail */
		o->restart = v;
		break;
	case O_SETTING:
		setting(o, strcmp(table[k].name, "dns-opt") ? table[k].name : "dns-option", v);
		break;
	case O_READ_ONLY: setting(o, "read-only", "true"); break;
	case O_NO_NET: o->no_net = 1; break;
	case O_MAC_FILES: o->mac_files = 1; break;
	case O_NO_MAC_FILES: o->mac_files = -1; break;
	case O_NO_CWD: o->no_cwd = 1; break;
	case O_RM: o->rm = 1; break;
	case O_DEBUG: o->debug = 1; break;
	case O_DETACH: o->detach = 1; break;
	case O_INTERACTIVE: o->interactive = 1; break;
	case O_TTY: o->tty = 1; break;
	case O_NAME: o->name = v; break;
	case O_CIDFILE: o->cidfile = v; break;
	case O_STOP_SIGNAL: signal_number(v); o->stop_signal = v; break;
	case O_STOP_TIMEOUT: stop_seconds(v); o->stop_timeout = v; break;
	case O_HELP: usage(); exit(0);
	}
}

/* Docker's sizes for --log-opt max-size: 100, 10k, 10m, 1g; -1 if not one */
long long log_size(const char *s)
{
	char *end;
	double v = strtod(s, &end);

	if (end == s || v <= 0)
		return -1;
	switch (tolower((unsigned char)*end)) {
	case 0: return (long long)v;
	case 'k': v *= 1024; break;
	case 'm': v *= 1 << 20; break;
	case 'g': v *= 1 << 30; break;
	default: return -1;
	}
	if (end[1] && !((end[1] == 'b' || end[1] == 'B') && !end[2]))
		return -1;
	return (long long)v;
}

/* Parse options from V; returns the index of the first other word. */
int parse(struct opts *o, int argc, char **argv)
{
	for (int i = 0; i < argc; i++) {
		const char *a = argv[i], *v;
		size_t k;

		if (!strcmp(a, "--"))
			return i + 1;
		if (a[0] != '-' || !a[1])
			return i;
		if (a[1] == '-') {
			size_t n = strcspn(a + 2, "=");

			for (k = 0; k < N_TABLE; k++)
				if (strlen(table[k].name) == n && !strncmp(a + 2, table[k].name, n))
					break;
			if (k == N_TABLE)
				fail("unknown option %s (see linoxs run --help)", a);
			v = a[2 + n] ? a + 2 + n + 1 : NULL;
			/* docker's is without a value, so only this very word is one */
			if (!strcmp(table[k].name, "init") && (v ? !strcmp(v, "systemd") :
			    i + 1 < argc && !strcmp(argv[i + 1], "systemd"))) {
				i += !v;
				o->systemd = 1;
				continue;
			}
			if (table[k].what > O_FLAGS) {
				if (v && !strcmp(v, "false") && table[k].what == O_SIG_PROXY)
					fail("%s: signals are always passed on", a);
				if (v && !strcmp(v, "false"))
					continue;
				if (v && strcmp(v, "true"))
					fail("%s: want true or false", a);
			} else if (!v) {
				if (++i >= argc)
					fail("%s needs a value", a);
				v = argv[i];
			}
			set(o, (int)k, v);
			continue;
		}
		/* -h alone asks for help; docker's -h NAME is --hostname */
		if (!strcmp(a, "-h") && i + 1 == argc) {
			usage();
			exit(0);
		}
		for (const char *c = a + 1; *c; c++) {
			for (k = 0; k < N_TABLE; k++)
				if (table[k].letter == *c)
					break;
			if (k == N_TABLE)
				fail("unknown option -%c in %s (see linoxs run --help)", *c, a);
			if (table[k].what > O_FLAGS) {
				set(o, (int)k, NULL);
				continue;
			}
			v = c[1] == '=' ? c + 2 : c + 1;
			if (!c[1]) {
				if (++i >= argc)
					fail("%s needs a value", a);
				v = argv[i];
			}
			set(o, (int)k, v);
			break;
		}
	}
	return argc;
}

/* ---- -v, --mount, --tmpfs ---- */

static void make_dirs(const char *path)
{
	char *p = strdup(path);

	for (char *s = p + 1; (s = strchr(s, '/')); s++) {
		*s = 0;
		mkdir(p, 0755);
		*s = '/';
	}
	mkdir(p, 0755);
	free(p);
}

/*
 * Check -v options and put them in the form that init takes:
 *   HOST:GUEST[:ro]        a directory
 *   HOST:GUEST:[ro,]file   one file
 *   tmpfs:GUEST[:OPTIONS]  memory
 *   NAME:GUEST[:ro][,nocopy]  a named volume (volume.c); NAME has no '/'
 * which is accepted here too, as environments save it.
 */
void volumes(const struct list *vols, struct list *out)
{
	for (int v = 0; v < vols->n; v++) {
		const char *all = vols->v[v];
		char *spec = strdup(all), *guest = strchr(spec, ':'), *opt, *w;
		int ro = 0, named, nocopy = 0;
		struct stat st;

		/* -v GUEST: in docker a new volume, to keep the data out of
		 * the container's layer. Here that is where it is anyway. */
		if (!guest && spec[0] == '/')
			continue;
		if (!guest || !guest[1] || guest == spec)
			fail("--volume %s: want HOST:GUEST[:ro]", all);
		*guest++ = 0;
		opt = strchr(guest, ':');
		if (opt)
			*opt++ = 0;
		if (guest[0] != '/')
			fail("--volume %s: guest path must be absolute", all);
		if (!strcmp(spec, "tmpfs")) {
			add(out, xasprintf("tmpfs:%s%s%s", guest, opt ? ":" : "", opt ? opt : ""));
			continue;
		}
		named = !strchr(spec, '/');
		while ((w = strsep(&opt, ","))) {
			if (!strcmp(w, "ro") || !strcmp(w, "readonly"))
				ro = 1;
			else if (named && !strcmp(w, "nocopy"))
				nocopy = 1;
			/* the others say what is so here in any case */
			else if (strcmp(w, "rw") && strcmp(w, "z") && strcmp(w, "Z") &&
				 strcmp(w, "cached") && strcmp(w, "delegated") &&
				 strcmp(w, "consistent") && strcmp(w, "file"))
				fail("--volume %s: option must be ro or rw", all);
		}
		if (named) {
			if (!good_name(spec))
				fail("--volume %s: %s is not a volume's name; for a directory, write ./%s",
				     all, spec, spec);
			if (!stat(spec, &st))
				fprintf(stderr, "linoxs: %s is a named volume, not the one here on the Mac; "
					"for that, write ./%s\n", spec, spec);
			add(out, xasprintf("%s:%s%s%s%s", spec, guest, ro || nocopy ? ":" : "",
					   ro ? "ro" : "", nocopy ? ro ? ",nocopy" : "nocopy" : ""));
			continue;
		}
		if (stat(spec, &st)) {
			make_dirs(spec);	/* as docker does */
			if (stat(spec, &st))
				fail("--volume %s: %s: %s", all, spec, strerror(errno));
			fprintf(stderr, "linoxs: made the directory %s\n", spec);
		}
		char *h = absolute(spec);
		if (strchr(h, ':'))
			fail("--volume %s: host path contains ':'", all);
		add(out, xasprintf("%s:%s%s%s%s", h, guest, ro ? ":ro" : "",
				   S_ISDIR(st.st_mode) ? "" : ro ? "," : ":",
				   S_ISDIR(st.st_mode) ? "" : "file"));
	}
}

/* --mount type=bind,source=HOST,target=GUEST[,readonly], type=tmpfs, or
 * type=volume,source=NAME,target=GUEST[,readonly][,volume-nocopy] */
static void mount_option(struct opts *o, const char *all)
{
	char *spec = strdup(all), *w;
	const char *type = "volume", *src = NULL, *dst = NULL, *size = NULL;
	int ro = 0, nocopy = 0;
	struct stat st;

	while ((w = strsep(&spec, ","))) {
		char *v = strchr(w, '=');

		if (v)
			*v++ = 0;
		if (v && !strcmp(w, "type"))
			type = v;
		else if (v && (!strcmp(w, "source") || !strcmp(w, "src")))
			src = v;
		else if (v && (!strcmp(w, "target") || !strcmp(w, "dst") || !strcmp(w, "destination")))
			dst = v;
		else if (!strcmp(w, "readonly") || !strcmp(w, "ro"))
			ro = !v || !strcmp(v, "true") || !strcmp(v, "1");
		else if (!strcmp(w, "volume-nocopy"))
			nocopy = !v || !strcmp(v, "true") || !strcmp(v, "1");
		else if (v && !strcmp(w, "tmpfs-size"))
			size = v;
		else if (strcmp(w, "consistency") && strcmp(w, "bind-propagation"))
			fail("--mount %s: %s is not supported", all, w);
	}
	if (!dst || dst[0] != '/')
		fail("--mount %s: needs target=, an absolute path", all);
	if (!strcmp(type, "tmpfs")) {
		add(&o->vols, xasprintf("tmpfs:%s%s%s", dst, size ? ":size=" : "", size ? size : ""));
	} else if (!strcmp(type, "bind")) {
		if (!src)
			fail("--mount %s: needs source=", all);
		if (stat(src, &st))		/* here docker makes nothing */
			fail("--mount %s: %s: %s", all, src, strerror(errno));
		add(&o->vols, xasprintf("%s:%s%s", absolute(src), dst, ro ? ":ro" : ""));
	} else if (strcmp(type, "volume")) {
		fail("--mount %s: only type=bind, volume or tmpfs", all);
	} else if (src) {		/* without: as -v GUEST */
		if (strchr(src, '/'))
			fail("--mount %s: %s is not a volume's name; a directory needs type=bind", all, src);
		add(&o->vols, xasprintf("%s:%s:%s%s", src, dst, ro ? "ro" : "rw", nocopy ? ",nocopy" : ""));
	}
}

/* ---- -p ---- */

/* N or N-M at *S; *S moves past it. */
static int ports_at(char **s, int *from, int *to)
{
	char *e;
	long a = strtol(*s, &e, 10), b = a;

	if (e == *s)
		return 0;
	if (*e == '-') {
		*s = e + 1;
		b = strtol(*s, &e, 10);
		if (e == *s)
			return 0;
	}
	*s = e;
	*from = (int)a;
	*to = (int)b;
	return a >= 1 && b <= 65535 && a <= b;
}

/* As --cpus: QUOTA of every PERIOD microseconds; NULL: no limit */
const char *cpus_of(const char *quota, const char *period)
{
	const char *const v[] = { quota ? quota : "0", period ? period : "0" };
	long n[2];

	for (int i = 0; i < 2; i++) {
		char *e;
		n[i] = strtol(v[i], &e, 10);
		if (!*v[i] || *e)
			fail("--cpu-%s %s: want a number", i ? "period" : "quota", v[i]);
	}
	if (n[1] && (n[1] < 1000 || n[1] > 1000000))
		fail("--cpu-period %s: want 1000 to 1000000 microseconds", v[1]);
	if (n[0] <= 0)
		return NULL;
	if (n[0] < 1000)
		fail("--cpu-quota %s: at least 1000 microseconds", v[0]);
	return xasprintf("%.3f", (double)n[0] / (double)(n[1] ? n[1] : 100000));
}

/* -P: every port that the image or --expose names, each at a free one here */
void ports_of_image(struct opts *o, const char *dir)
{
	struct list all = { 0 };

	if (!o->publish_all)
		return;
	image_ports(strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir, &all);
	for (int i = 0; i < o->expose.n; i++)
		add(&all, o->expose.v[i]);
	for (int i = 0; i < all.n; i++) {
		size_t n = strcspn(all.v[i], "/");
		int given = 0;

		if (all.v[i][n] && strcmp(all.v[i] + n, "/tcp")) {
			fprintf(stderr, "linoxs: -P: port %s is not published: UDP needs -p PORT:%s\n", all.v[i], all.v[i]);
			continue;
		}
		for (int k = 0; k < o->ports.n; k++) {		/* -p, or twice */
			const char *p = strrchr(o->ports.v[k], ':');
			p = p ? p + 1 : o->ports.v[k];
			given |= strcspn(p, "/") == n && !strncmp(p, all.v[i], n);
		}
		if (!given)
			add(&o->ports, xasprintf("%.*s", (int)n, all.v[i]));
	}
}

const char *ports_file;		/* where publish() writes what it did */

/* Listen on ADDR; port 0: a free one, stored in *port. -1 if not. */
static int listen_on(const char *addr, int *port)
{
	struct sockaddr_storage ss = { 0 };
	struct sockaddr_in *v4 = (void *)&ss;
	struct sockaddr_in6 *v6 = (void *)&ss;
	int six = strchr(addr, ':') != NULL, one = 1;
	socklen_t len = six ? sizeof(*v6) : sizeof(*v4);
	int fd = socket(six ? AF_INET6 : AF_INET, SOCK_STREAM, 0);

	if (fd < 0)
		return -1;
	ss.ss_family = six ? AF_INET6 : AF_INET;
	if (six)
		v6->sin6_port = htons(*port);
	else
		v4->sin_port = htons(*port);
	if (inet_pton(ss.ss_family, addr, six ? (void *)&v6->sin6_addr : (void *)&v4->sin_addr) != 1)
		errno = EADDRNOTAVAIL;
	else {
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		if (six)
			setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
		if (!bind(fd, (struct sockaddr *)&ss, len) && !listen(fd, SOMAXCONN) &&
		    !getsockname(fd, (struct sockaddr *)&ss, &len)) {
			*port = ntohs(six ? v6->sin6_port : v4->sin_port);
			fcntl(fd, F_SETFD, FD_CLOEXEC);	/* not for the helper */
			return fd;
		}
	}
	int e = errno;
	close(fd);
	errno = e;
	return -1;
}

/*
 * -p [[ADDR:]HOST:]GUEST[/tcp|/udp], HOST and GUEST a port or FROM-TO.
 *
 * TCP: listen on the Mac, for the guest kernel to accept from
 * (os-linoxs/hostport.c), so that the data does not pass through the NAT.
 * UDP is the NAT's: one -p for each port goes to UDP.
 */
void publish(const struct list *specs, struct list *udp, struct port *tcp, int *ntcp)
{
	FILE *said = ports_file ? fopen(ports_file, "w") : NULL;

	*ntcp = 0;
	for (int k = 0; k < specs->n; k++) {
		const char *all = specs->v[k];
		char *s = strdup(all), *proto = strchr(s, '/'), *addr = NULL, *last, *prev;
		int hf = 0, ht = 0, gf, gt, is_udp = 0;

		if (proto) {
			*proto++ = 0;
			is_udp = !strcmp(proto, "udp");
			if (!is_udp && strcmp(proto, "tcp"))
				goto bad;
		}
		/* From the end: an IPv6 address has colons of its own. */
		if ((last = strrchr(s, ':'))) {
			*last++ = 0;
			if ((prev = strrchr(s, ':'))) {
				*prev++ = 0;
				addr = s;
				s = prev;
			}
			if (*s && (!ports_at(&s, &hf, &ht) || *s))
				goto bad;
			if (!*s && !hf && !addr)
				goto bad;
			s = last;
		}
		if (!ports_at(&s, &gf, &gt) || *s)
			goto bad;
		if (hf && ht - hf != gt - gf)
			fail("-p %s: the two ranges differ in length", all);
		if (addr && addr[0] == '[' && addr[strlen(addr) - 1] == ']') {
			addr[strlen(addr) - 1] = 0;
			addr++;
		}
		struct in6_addr any;
		if (addr && inet_pton(strchr(addr, ':') ? AF_INET6 : AF_INET, addr, &any) != 1)
			goto bad;
		const char *on = addr ? addr : "127.0.0.1";
		for (int g = gf; g <= gt; g++) {
			int port = hf ? hf + g - gf : 0, fd;

			if (is_udp) {
				if (!port)
					fail("-p %s: UDP needs a port on the Mac too", all);
				if (strchr(on, ':'))
					fail("-p %s: UDP is for IPv4 addresses", all);
				add(udp, xasprintf("%s:%d:%d/udp", on, port, g));
				if (said)
					fprintf(said, "%d/udp %s:%d\n", g, on, port);
				continue;
			}
			if (*ntcp + 2 > MAX_TCP_PORTS)
				fail("too many published ports (at most %d)", MAX_TCP_PORTS / 2);
			fd = listen_on(on, &port);
			if (fd < 0)
				fail("cannot listen on %s:%d/tcp: %s", on, port, strerror(errno));
			tcp[(*ntcp)++] = (struct port){ fd, g };
			if (said)
				fprintf(said, strchr(on, ':') ? "%d/tcp [%s]:%d\n" : "%d/tcp %s:%d\n", g, on, port);
			else if (!hf)
				fprintf(stderr, "linoxs: port %d is at %s:%d\n", g, on, port);
			/* "localhost" is ::1 as well, for many programs the first
			 * they try. If another program has it, then not. */
			if (!addr && (fd = listen_on("::1", &port)) >= 0)
				tcp[(*ntcp)++] = (struct port){ fd, g };
		}
		continue;
bad:
		fail("bad -p %s (want [[ADDR:]HOST:]GUEST[/tcp|/udp], HOST and GUEST "
		     "a port or a range FROM-TO)", all);
	}
	if (said)
		fclose(said);
}

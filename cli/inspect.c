// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs inspect, as docker's: what is known of containers, environments,
 * images and volumes, as JSON or with --format. The names and places of the
 * fields are docker's; those that have no meaning here are left out, so that
 * asking for one is an error and not a made-up answer.
 */
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "env.h"
#include "json.h"

void time_text(long long ms, char s[64])
{
	time_t t = ms / 1000;

	strftime(s, 64, "%Y-%m-%dT%H:%M:%S", gmtime(&t));
	snprintf(s + strlen(s), 64 - strlen(s), ".%03lldZ", ms % 1000);
}

static struct js *when(long long ms)
{
	char s[64];

	if (!ms)
		return js_str("0001-01-01T00:00:00Z");
	time_text(ms, s);
	return js_str(strdup(s));
}

char *read_file(const char *path)
{
	struct buf b = { 0 };
	char part[4096];
	size_t n;
	FILE *f = fopen(path, "r");

	if (!f)
		return NULL;
	puts_(&b, "");
	while ((n = fread(part, 1, sizeof(part), f)) > 0)
		put(&b, part, n);
	fclose(f);
	return b.s;
}

/* ---- images ---- */

/* As the store names them: docker.io/library/alpine:3, from alpine:3 */
static char *full_name(const char *w)
{
	const char *slash = strchr(w, '/');
	size_t host = slash ? (size_t)(slash - w) : 0;
	int has_host = slash && (memchr(w, '.', host) || memchr(w, ':', host) || !strncmp(w, "localhost/", 10));
	char *s = has_host ? strdup(w) : xasprintf("docker.io/%s%s", slash ? "" : "library/", w);
	const char *last = strrchr(s, '/');

	return strchr(last, ':') || strchr(last, '@') ? s : xasprintf("%s:latest", s);
}

static char *short_name(const char *full)
{
	if (!strncmp(full, "docker.io/library/", 18))
		return strdup(full + 18);
	return strdup(strncmp(full, "docker.io/", 10) ? full : full + 10);
}

/* A file name in refs: "/" and "%" are written as %2F and %25 */
static char *decoded(const char *file)
{
	char *s = strdup(file), *o = s;

	for (const char *p = file; *p; p++) {
		unsigned c;
		if (*p == '%' && sscanf(p + 1, "%2x", &c) == 1) {
			*o++ = (char)c;
			p += 2;
		} else {
			*o++ = *p;
		}
	}
	*o = 0;
	return s;
}

/* The ID (hex) of the image W, a name or the start of an ID; or NULL. TAGS:
 * all its names. */
static char *find_image(const char *w, struct list *tags)
{
	char *want = full_name(w), *id = NULL;
	const char *hex = strncmp(w, "sha256:", 7) ? w : w + 7;
	int is_hex = strlen(hex) >= 4 && strspn(hex, "0123456789abcdef") == strlen(hex);
	struct dirent *e;

	/* a name counts before an ID; a name's arm64 image before its amd64 one
	 * (refs-amd64, decision 0022) */
	for (int pass = 0; pass < 6; pass++) {
		const char *dir = pass % 2 ? "refs-amd64" : "refs";
		DIR *d = opendir(xasprintf("%s/%s", home(), dir));
		while (d && (e = readdir(d))) {
			char *line = *e->d_name == '.' ? NULL :
				read_line(xasprintf("%s/%s/%s", home(), dir, e->d_name));
			if (!line || strncmp(line, "sha256:", 7))
				continue;
			line += 7;
			line[strcspn(line, " \n")] = 0;
			char *name = decoded(e->d_name);
			if (pass / 2 == 0 && !id && !strcmp(name, want))
				id = line;
			else if (pass / 2 == 1 && !id && is_hex && !strncmp(line, hex, strlen(hex)))
				id = line;
			else if (pass / 2 == 2 && id && tags && !strcmp(line, id))
				add(tags, short_name(name));
		}
		if (d)
			closedir(d);
	}
	return id;
}

/* The image's own description, {} if it is not there any more */
struct js *image_config(const char *id)
{
	char *text = id ? read_file(xasprintf("%s/blobs/sha256/%s", home(), id)) : NULL;
	struct js *c = text ? js_parse(text) : NULL;

	return c && c->t == JS_OBJ ? c : js_obj();
}

static void take(struct js *to, const struct js *from, const char *key, const char *as)
{
	struct js *v = js_get(from, key);

	if (v)
		js_set(to, as, v);
}

static struct js *image(const char *w)
{
	struct list tags = { 0 };
	char *id = find_image(w, &tags);
	struct stat st;

	if (!id)
		return NULL;
	struct js *c = image_config(id), *o = js_obj(), *run = js_get(c, "config");
	js_set(o, "Id", js_str(xasprintf("sha256:%s", id)));
	js_set(o, "RepoTags", js_list(&tags));
	take(o, c, "created", "Created");
	take(o, c, "author", "Author");
	js_set(o, "Config", run ? run : js_obj());
	take(o, c, "architecture", "Architecture");
	take(o, c, "variant", "Variant");
	take(o, c, "os", "Os");
	if (!stat(xasprintf("%s/images/%s/rootfs.ext4", home(), id), &st))
		js_set(o, "Size", js_num((long long)st.st_blocks * 512));
	struct js *fs = js_get(c, "rootfs"), *r = js_obj();
	if (fs) {
		take(r, fs, "type", "Type");
		take(r, fs, "diff_ids", "Layers");
		js_set(o, "RootFS", r);
	}
	return o;
}

void image_ports(const char *id, struct list *l)
{
	struct js *x = js_get(js_get(image_config(id), "config"), "ExposedPorts");

	for (int i = 0; x && i < x->n; i++)
		add(l, x->v[i]->key);
}

const char *image_named(const char *file, const char **ref)
{
	struct list tags = { 0 };
	char *name = decoded(file), *id = find_image(name, &tags);

	*ref = short_name(name);
	return id;
}

const char *image_id(const char *w, struct list *tags)
{
	return find_image(w, tags);
}

int image_is(const char *ref, const char *w)
{
	return !strcmp(full_name(ref), full_name(w));
}

const char *image_full(const char *w)
{
	return full_name(w);
}

/* ---- volumes ---- */

static struct js *volume(const char *w)
{
	struct stat st;
	char *dir = xasprintf("%s/volumes/%s", home(), w);

	if (strchr(w, '/') || *w == '.' || stat(xasprintf("%s/disk.ext4", dir), &st))
		return NULL;
	struct js *o = js_obj();
	js_set(o, "CreatedAt", when((long long)st.st_birthtimespec.tv_sec * 1000));
	js_set(o, "Driver", js_str("local"));
	js_set(o, "Labels", js_null());
	js_set(o, "Mountpoint", js_str(xasprintf("%s/disk.ext4", dir)));	/* a disk, not a folder */
	js_set(o, "Name", js_str(w));
	js_set(o, "Options", js_null());
	js_set(o, "Scope", js_str("local"));
	return o;
}

/* ---- containers and environments ---- */

long long mem_bytes(const char *s)
{
	char *e;
	double v = s ? strtod(s, &e) : 0;

	if (!s)
		return 0;
	switch (*e | 32) {
	case 'g': return (long long)(v * (1 << 30));
	case 'm': return (long long)(v * (1 << 20));
	case 'k': return (long long)(v * 1024);
	}
	return (long long)v;
}

/* The strings NAME=... of o->set */
static struct js *settings(const struct opts *o, const char *name)
{
	struct list l = { 0 };
	size_t n = strlen(name);

	for (int i = 0; i < o->set.n; i++)
		if (!strncmp(o->set.v[i], name, n) && o->set.v[i][n] == '=')
			add(&l, o->set.v[i] + n + 1);
	return js_list(&l);
}

static struct js *binding(const char *ip, const char *port)
{
	struct js *a = js_arr(), *b = js_obj();

	js_set(b, "HostIp", js_str(ip));
	js_set(b, "HostPort", js_str(port));
	return js_add(a, b);
}

/* -p's "[[IP:]PORT:]PORT[/PROTO]": "PORT/PROTO" */
static char *port_spec(const char *spec, const char **ip, const char **host)
{
	char *s = strdup(spec), *proto = strchr(s, '/'), *c;

	if (proto)
		*proto++ = 0;
	*ip = *host = "";
	c = strrchr(s, ':');
	if (c) {
		char *rest = s, *d;
		*c++ = 0;
		d = strrchr(rest, ':');
		if (d) {
			*d++ = 0;
			*ip = rest;
			rest = d;
		}
		*host = rest;
	}
	return xasprintf("%s/%s", c ? c : s, proto ? proto : "tcp");
}

static struct js *mount(const char *v)
{
	struct js *m = js_obj();
	char *s = strdup(v), *dst, *how;
	int tmpfs = !strncmp(s, "tmpfs:", 6), named = !tmpfs && is_named(s), ro;

	dst = strchr(s, ':');
	*dst++ = 0;
	how = strchr(dst, ':');
	if (how)
		*how++ = 0;
	ro = how && (!strncmp(how, "ro", 2) || strstr(how, ",ro"));
	js_set(m, "Type", js_str(tmpfs ? "tmpfs" : named ? "volume" : "bind"));
	if (named)
		js_set(m, "Name", js_str(s));
	js_set(m, "Source", js_str(tmpfs ? "" : named ? xasprintf("%s/volumes/%s/disk.ext4", home(), s) : s));
	js_set(m, "Destination", js_str(dst));
	if (named)
		js_set(m, "Driver", js_str("local"));
	js_set(m, "Mode", js_str(how ? how : ""));
	js_set(m, "RW", js_bool(!ro));
	return m;
}

static struct js *args_of(const char *path, struct list *all)
{
	struct list l = { 0 };

	read_args(path, &l);
	for (int i = 0; i < l.n; i++)
		add(all, l.v[i]);
	return js_list(&l);
}

/* The image, as it was when this was made */
const char *env_image(const char *name)
{
	char *img_name = read_line(file_of(name, "image")), line[256];
	const char *img = NULL;
	FILE *f = fopen(file_of(name, "image"), "r");

	if (f && fgets(line, sizeof(line), f) && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		img = strdup(line);
	}
	if (f)
		fclose(f);
	return img || !img_name ? img : find_image(img_name, NULL);
}

static struct js *or_unset(struct js *x)
{
	if (!x) {
		x = js_null();
		x->unset = 1;
	}
	return x;
}

static struct js *container(const char *w)
{
	const char *name = find_any(w);
	if (name && env_words == is_container(name))
		name = NULL;	/* the other kind's (decision 0028) */
	struct opts o = { 0 };
	long long created = 0;
	char id[65] = "";
	struct stat dir;

	if (!name)
		return NULL;
	FILE *f = fopen(file_of(name, "id"), "r");
	int con = f != NULL;
	if (f) {
		if (fscanf(f, "%64[0-9a-f] %lld", id, &created) < 1)
			id[0] = 0;
		fclose(f);
	}
	if (!created && !stat(dir_of(name), &dir))
		created = (long long)dir.st_birthtimespec.tv_sec * 1000;
	saved_options(name, &o);
	int up = is_up(name);		/* before its state */
	struct state st = get_state(name);
	int paused = up && is_paused(name);
	const char *state = paused ? "paused" : con ? up && st.started && !st.finished ? "running" : st.started ? "exited" : "created" :
		up ? "running" : "exited";
	if (con && !strcmp(state, "exited") && !st.finished)
		st.status = 255;	/* linoxs or the Mac went down with it */

	char *img_name = read_line(file_of(name, "image"));
	const char *img = env_image(name);
	struct js *run = js_get(image_config(img), "config");

	struct js *c = js_obj(), *s = js_obj(), *h = js_obj(), *k = js_obj(), *net = js_obj(), *x;
	struct list all = { 0 }, rest = { 0 };
	struct js *entry = args_of(file_of(name, "entrypoint"), &all), *cmd = args_of(file_of(name, "cmd"), &all);

	js_set(c, "Id", js_str(con ? id : name));
	js_set(c, "Created", when(created));
	js_set(c, "Path", js_str(all.n ? all.v[0] : ""));
	for (int i = 1; i < all.n; i++)
		add(&rest, all.v[i]);
	js_set(c, "Args", rest.n ? js_list(&rest) : js_arr());

	js_set(s, "Status", js_str(state));
	js_set(s, "Running", js_bool(paused || !strcmp(state, "running")));
	js_set(s, "Paused", js_bool(paused));
	js_set(s, "Restarting", js_bool(0));
	js_set(s, "Dead", js_bool(0));
	js_set(s, "ExitCode", js_num(st.status));
	js_set(s, "Error", js_str(""));
	js_set(s, "StartedAt", when(st.started));
	js_set(s, "FinishedAt", when(st.finished));
	struct js *health = health_state(name);
	if (health && !paused && strcmp(state, "running"))		/* also if its keeper was killed */
		js_set(health, "Status", js_str("unhealthy"));
	js_set(s, "Health", or_unset(health));
	js_set(c, "State", s);

	js_set(c, "Image", js_str(img ? xasprintf("sha256:%s", img) : ""));
	if (con)
		js_set(c, "LogPath", js_str(file_of(name, "output")));
	js_set(c, "Name", js_str(xasprintf("/%s", name)));
	js_set(c, "RestartCount", js_num(restart_count(name)));
	js_set(c, "Platform", js_str("linux"));

	struct list binds = { 0 };
	struct js *mounts = js_arr(), *tmpfs = js_obj(), *asked = js_obj(), *open = js_obj(), *exposed = js_obj();
	for (int i = 0; i < o.vols.n; i++) {
		x = mount(o.vols.v[i]);
		if (!strncmp(o.vols.v[i], "tmpfs:", 6)) {	/* only there, as docker's */
			js_set(tmpfs, js_get(x, "Destination")->s, js_get(x, "Mode"));
			continue;
		}
		js_add(mounts, x);
		add(&binds, o.vols.v[i]);
	}
	x = js_get(run, "ExposedPorts");
	for (int i = 0; x && i < x->n; i++) {
		js_set(exposed, x->v[i]->key, js_obj());
		js_set(open, x->v[i]->key, js_null());
	}
	for (int i = 0; i < o.expose.n; i++)
		js_set(exposed, strchr(o.expose.v[i], '/') ? o.expose.v[i] : xasprintf("%s/tcp", o.expose.v[i]), js_obj());
	for (int i = 0; i < o.ports.n; i++) {
		const char *ip, *host, *guest = port_spec(o.ports.v[i], &ip, &host);
		js_set(asked, guest, binding(ip, host));
		js_set(exposed, guest, js_obj());
	}
	js_set(h, "Binds", js_list(&binds));
	js_set(h, "NetworkMode", js_str(o.no_net ? "none" : "bridge"));
	js_set(h, "PortBindings", asked);
	x = js_obj();
	int max = 0, policy = restart_policy(o.restart, &max);
	js_set(x, "Name", js_str(restart_name(policy)));
	js_set(x, "MaximumRetryCount", js_num(max));
	js_set(h, "RestartPolicy", x);
	js_set(h, "AutoRemove", js_bool(o.rm));
	x = js_obj();
	js_set(x, "Type", js_str(o.log_driver ? o.log_driver : "json-file"));
	struct js *lc = js_obj();
	for (int i = 0; i < o.log_opts.n; i++) {
		const char *v = o.log_opts.v[i], *eq = strchr(v, '=');
		if (eq)
			js_set(lc, strndup(v, (size_t)(eq - v)), js_str(eq + 1));
	}
	js_set(x, "Config", lc);
	js_set(h, "LogConfig", x);
	js_set(h, "Links", js_list(&o.links));
	js_set(h, "CapAdd", settings(&o, "cap-add"));
	js_set(h, "CapDrop", settings(&o, "cap-drop"));
	js_set(h, "Dns", settings(&o, "dns"));
	js_set(h, "DnsOptions", settings(&o, "dns-option"));
	js_set(h, "DnsSearch", settings(&o, "dns-search"));
	js_set(h, "ExtraHosts", js_list(&o.hosts));
	js_set(h, "GroupAdd", settings(&o, "group-add"));
	js_set(h, "ReadonlyRootfs", js_bool(settings(&o, "read-only")->n));
	js_set(h, "SecurityOpt", settings(&o, "security-opt"));
	if (tmpfs->n)
		js_set(h, "Tmpfs", tmpfs);
	js_set(h, "Memory", js_num(mem_bytes(o.mem)));
	js_set(h, "NanoCpus", js_num(o.cpus ? (long long)(strtod(o.cpus, NULL) * 1e9) : 0));
	js_set(c, "HostConfig", h);
	js_set(c, "Mounts", mounts);

	/* Its environment: its own first, then what is left of the image's */
	struct list env = { 0 }, theirs = { 0 };
	for (int i = 0; i < o.env.n; i++)
		add(&env, o.env.v[i]);
	if (!access(file_of(name, "env"), F_OK))
		env_file(&theirs, file_of(name, "env"));
	for (int i = 0; i < theirs.n; i++) {
		size_t n = strcspn(theirs.v[i], "=") + 1;
		int own = 0;
		for (int j = 0; j < o.env.n; j++)
			own |= !strncmp(o.env.v[j], theirs.v[i], n);
		if (!own)
			add(&env, theirs.v[i]);
	}
	char *user = read_line(file_of(name, "user")), *work = read_line(file_of(name, "workdir"));
	js_set(k, "Hostname", js_str(o.hostname ? o.hostname : con ? xasprintf("%.12s", id) : name));
	js_set(k, "User", js_str(o.user ? o.user : user));
	if (exposed->n)
		js_set(k, "ExposedPorts", exposed);
	js_set(k, "Tty", js_bool(o.tty));
	js_set(k, "OpenStdin", js_bool(o.interactive));
	js_set(k, "Env", js_list(&env));
	js_set(k, "Cmd", cmd);
	js_set(k, "Healthcheck", or_unset(health_config(name)));
	js_set(k, "Image", js_str(img_name));
	js_set(k, "Volumes", js_get(run, "Volumes") ? js_get(run, "Volumes") : js_null());
	js_set(k, "WorkingDir", js_str(o.workdir ? o.workdir : work));
	js_set(k, "Entrypoint", entry);
	struct js *labels = js_obj();
	x = js_get(run, "Labels");
	for (int i = 0; x && i < x->n; i++)
		js_set(labels, x->v[i]->key, x->v[i]);
	for (int i = 0; i < o.labels.n; i++) {
		size_t n = strcspn(o.labels.v[i], "=");
		js_set(labels, strndup(o.labels.v[i], n), js_str(o.labels.v[i][n] ? o.labels.v[i] + n + 1 : ""));
	}
	js_set(k, "Labels", labels);
	char *sig = read_line(file_of(name, "stopsignal"));
	if (o.stop_signal || (sig && *sig))
		js_set(k, "StopSignal", js_str(o.stop_signal ? o.stop_signal : sig));
	if (o.stop_timeout)
		js_set(k, "StopTimeout", js_num(atoll(o.stop_timeout)));
	js_set(c, "Config", k);

	/* The network of its own machine: the Mac reaches it only by ports. */
	struct list guest = { 0 }, host = { 0 };
	if (up)
		ports_of(name, &guest, &host);
	for (int i = 0; i < guest.n; i++) {
		char *a = strdup(host.v[i]), *p = strrchr(a, ':');
		if (!p)
			continue;
		*p++ = 0;
		js_set(open, guest.v[i], binding(a, p));
	}
	js_set(net, "Ports", up ? open : js_obj());
	struct js *nets = js_obj();
	x = js_obj();
	int on = up && !o.no_net;
	js_set(x, "Gateway", js_str(on ? "10.0.2.2" : ""));
	js_set(x, "IPAddress", js_str(on ? "10.0.2.15" : ""));
	js_set(x, "IPPrefixLen", js_num(on ? 24 : 0));
	js_set(x, "MacAddress", js_str(o.mac_address ? o.mac_address : ""));
	js_set(nets, o.no_net ? "none" : "bridge", x);
	for (int i = 0; i < o.networks.n; i++) {	/* user-defined (network.c) */
		const char *a = net_address(o.networks.v[i], name);
		struct js *y = js_obj();
		js_set(y, "IPAddress", js_str(a && up ? a : ""));
		js_set(y, "IPPrefixLen", js_num(a && up ? 24 : 0));
		struct js *al = js_arr();
		js_set(y, "Aliases", al);
		js_set(nets, o.networks.v[i], y);
	}
	js_set(net, "Networks", nets);
	js_set(c, "NetworkSettings", net);
	return c;
}

const char *inspect_type;

int inspect(int argc, char **argv)
{
	const char *format = NULL, *type = inspect_type;
	const struct word_opt t[] = { { "format", 'f', 0, &format, 0 }, { "type", 0, 0, &type, 0 }, { 0 } };
	const char *use = "inspect [-f FORMAT] [--type container|image|volume] NAME...";
	struct list w = word_options(argc, argv, t, use), missing = { 0 };
	struct js *all = js_arr();
	int status = 0;

	if (!w.n)
		fail("usage: linoxs %s", use);
	if (type && strcmp(type, "container") && strcmp(type, "image") && strcmp(type, "volume"))
		fail("--type %s: only container, image and volume here", type);
	if (format && !strcmp(format, "json"))
		format = "{{json .}}";
	for (int i = 0; i < w.n; i++) {
		struct js *x = NULL;
		if (!type || *type == 'c')
			x = container(w.v[i]);
		if (!x && (!type || *type == 'i'))
			x = image(w.v[i]);
		if (!x && (!type || *type == 'v'))
			x = volume(w.v[i]);
		if (!x) {
			add(&missing, w.v[i]);
			continue;
		}
		js_add(all, x);
		if (!format)
			continue;
		int syntax = 0;
		char *err, *text = js_format(format, x, &err, &syntax);
		if (syntax)
			fail_status = 64;	/* as docker */
		else
			puts(text ? text : "");
		if (!text)
			fail("--format: %s", err);
	}
	if (!format) {
		struct buf b = { 0 };
		js_print(&b, all, 0);
		puts(b.s);
	}
	fflush(stdout);
	for (int i = 0; i < missing.n; i++) {
		fprintf(stderr, "linoxs: no such %s: %s\n", type ? type : "container, image or volume", missing.v[i]);
		if (!env_words && env_exists(missing.v[i]) && !is_container(missing.v[i]))
			fprintf(stderr, "linoxs: %s is an environment: linoxs env inspect %s\n",
				missing.v[i], missing.v[i]);
		status = 1;
	}
	return status;
}

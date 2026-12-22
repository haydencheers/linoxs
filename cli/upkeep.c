// SPDX-License-Identifier: GPL-2.0
/*
 * docker's words for looking after things: pause, update, the prunes,
 * system df, version. What deletes asks first, as docker does.
 */
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <libproc.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "env.h"
#include "json.h"

/* ---- pause, unpause ---- */

/*
 * The file `paused` has the process ID of its VM. If the keeper was killed
 * meanwhile, nobody would ever let the VM go on, and it has the disk: do it
 * here. It finds its keeper gone, and ends.
 */
int is_paused(const char *name)
{
	char *pid = read_line(file_of(name, "paused")), path[PROC_PIDPATHINFO_MAXSIZE];
	struct proc_bsdshortinfo info;
	int vm = pid ? atoi(pid) : 0;

	if (!pid || !is_up(name))
		return 0;
	if (vm > 1 && proc_pidinfo(vm, PROC_PIDT_SHORTBSDINFO, 0, &info, sizeof(info)) == sizeof(info) &&
	    info.pbsi_ppid == 1 && proc_pidpath(vm, path, sizeof(path)) > 0 &&
	    strstr(path, "/linoxs-vm")) {
		unlink(file_of(name, "paused"));
		kill(vm, SIGCONT);
		return 0;
	}
	return 1;
}

static int hold(int argc, char **argv, int on)
{
	const struct word_opt t[] = { { 0 } };
	const char *word = on ? "pause" : "unpause";
	struct list w = word_options(argc, argv, t, word);
	int bad = 0, started;

	if (!w.n)
		fail("usage: linoxs %s NAME...", word);
	for (int i = 0; i < w.n; i++) {
		const char *name = find_con(w.v[i]), *why = NULL;
		struct buf b = { 0 };
		struct ses_frame f;

		if (!name)
			why = "no such container";
		else if (!is_up(name))
			why = "it is not running";
		else if (is_paused(name) == on)
			why = on ? "it is already paused" : "it is not paused";
		int s = why ? -1 : reach(name, NULL, &started);
		if (s >= 0) {
			put_frame(&b, 0, S_PAUSE, (uint32_t)on, NULL, 0);
			send_all(s, &b);
			if (recv(s, &f, sizeof(f), MSG_WAITALL) != sizeof(f) || f.type != S_PAUSE)
				why = "it was started by another version of linoxs, or has just ended";
			close(s);
		} else if (!why) {
			why = "it is not running";
		}
		if (why) {
			fprintf(stderr, "linoxs: %s %s: %s\n", word, w.v[i], why);
			bad = 1;
		} else {
			puts(w.v[i]);
		}
	}
	return bad;
}

int container_pause(int argc, char **argv)
{
	return hold(argc, argv, 1);
}

int container_unpause(int argc, char **argv)
{
	return hold(argc, argv, 0);
}

/* ---- update ---- */

/* The GUEST path of a saved -v */
static const char *guest_of(const char *spec)
{
	const char *g = strchr(spec, ':');
	return g ? g + 1 : spec;
}

static int same_guest(const char *spec, const char *path)
{
	const char *g = guest_of(spec);
	size_t n = strcspn(g, ":");
	size_t m = strlen(path);

	while (m > 1 && path[m - 1] == '/')
		m--;
	return n == m && !strncmp(g, path, n);
}

/* Shared folders and volumes from the next start: those at a path in GONE
 * go, those in ADD come (in place of one at the same path) */
static void change_volumes(const char *name, const struct list *gone, const struct list *add_)
{
	FILE *f = fopen(file_of(name, "options"), "r");
	struct list w = { 0 };
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	int found[64] = { 0 };

	while (f && (n = getline(&line, &cap, f)) > 0) {
		if (line[n - 1] == '\n')
			line[n - 1] = 0;
		add(&w, strdup(line));
	}
	if (f)
		fclose(f);
	const char *tmp = xasprintf("%s.new", file_of(name, "options"));
	FILE *o = fopen(tmp, "w");
	if (!o)
		fail("%s: %s", name, strerror(errno));
	for (int i = 0; i < w.n; i++) {
		int drop = 0;
		if (!strcmp(w.v[i], "-v") && i + 1 < w.n) {
			for (int k = 0; k < gone->n; k++)
				if (same_guest(w.v[i + 1], gone->v[k]))
					drop = 1, found[k < 64 ? k : 63] = 1;
			for (int k = 0; k < add_->n; k++)
				if (same_guest(w.v[i + 1], xasprintf("%.*s", (int)strcspn(guest_of(add_->v[k]), ":"), guest_of(add_->v[k]))))
					drop = 1;
		}
		if (drop) {
			i++;
			continue;
		}
		fprintf(o, "%s\n", w.v[i]);
	}
	for (int k = 0; k < add_->n; k++)
		fprintf(o, "-v\n%s\n", add_->v[k]);
	if (fclose(o) || rename(tmp, file_of(name, "options")))
		fail("%s: %s", name, strerror(errno));
	for (int k = 0; k < gone->n && k < 64; k++)
		if (!found[k])
			fprintf(stderr, "linoxs: %s: nothing was mounted at %s\n", name, gone->v[k]);
}

int container_update(int argc, char **argv)
{
	const char *mem = NULL, *cpus = NULL, *quota = NULL, *period = NULL, *restart = NULL, *size = NULL;
	struct list vols = { 0 }, gone = { 0 }, vabs = { 0 };
	int mac = 0, no_mac = 0;
	const struct word_opt t[] = { { "memory", 'm', 0, &mem, 0 }, { "cpus", 0, 0, &cpus, 0 },
		{ "cpu-quota", 0, 0, &quota, 0 }, { "cpu-period", 0, 0, &period, 0 },
		{ "volume", 'v', 0, 0, &vols }, { "volume-rm", 0, 0, 0, &gone }, { "restart", 0, 0, &restart, 0 },
		{ "mac-files", 0, &mac, 0, 0 }, { "no-mac-files", 0, &no_mac, 0, 0 },
		{ "size", 0, 0, &size, 0 }, { 0 } };
	const char *use = "update [-m SIZE] [--cpus NUMBER] [-v HOST:GUEST[:ro]] [--volume-rm GUEST] [--restart POLICY] "
			  "[--mac-files | --no-mac-files] [--size SIZE] NAME...";
	struct list w = word_options(argc, argv, t, use), found = { 0 };

	if (cpus && (quota || period))
		fail("--cpus and --cpu-quota or --cpu-period say the same: give one of them");
	if (quota || period)
		cpus = cpus_of(quota, period);
	if (!w.n || (!mem && !cpus && !vols.n && !gone.n && !restart && !mac && !no_mac && !size))
		fail("usage: linoxs %s", use);
	if (mac && no_mac)
		fail("--mac-files and --no-mac-files: give one of them");
	if (restart)
		restart_policy(restart, NULL);	/* or fail */
	if (mem && size_option(mem, 0) < 64 << 20)
		fail("--memory %s: at least 64m", mem);
	fail_status = 125;		/* as docker's, for a word it cannot read */
	cpu_count(cpus);
	fail_status = 1;
	volumes(&vols, &vabs);		/* checked, and with whole paths */
	for (int i = 0; i < w.n; i++)
		add(&found, must_find(w.v[i]));
	for (int i = 0; (mac || no_mac) && i < found.n; i++)
		if (is_container(found.v[i]))
			fail("%s: --mac-files is for environments; for a container, -v the folders it needs", w.v[i]);
	if (size)
		size_option(size, 0);	/* or fail */
	for (int i = 0; i < w.n; i++) {
		if (size)		/* first: it can fail */
			env_grow(found.v[i], size);
		if (gone.n || vabs.n)
			change_volumes(found.v[i], &gone, &vabs);
		/* Of two, the later counts. */
		FILE *f = fopen(file_of(found.v[i], "options"), "a");
		if (!f || (mem && fprintf(f, "-m\n%s\n", mem) < 0) ||
		    (cpus && fprintf(f, "--cpus\n%s\n", cpus) < 0) ||
		    (restart && fprintf(f, "--restart\n%s\n", restart) < 0) ||
		    ((mac || no_mac) && fputs(mac ? "--mac-files\n" : "--no-mac-files\n", f) < 0) || fclose(f))
			fail("%s: %s", found.v[i], strerror(errno));
		if (restart) {
			struct opts o = { 0 };
			saved_options(found.v[i], &o);
			if (o.rm && restart_policy(restart, NULL) != RESTART_NO)
				fail("%s was made with --rm: it cannot have --restart", found.v[i]);
		}
		puts(w.v[i]);
		if (is_up(found.v[i]) && (mem || cpus || vols.n || gone.n || mac || no_mac))
			fprintf(stderr, "linoxs: %s is running: from its next start\n", found.v[i]);
	}
	return 0;
}

/* ---- what takes room ---- */

/* "1.234GB", docker's way */
static const char *room(long long n)
{
	static const char *const u[] = { "B", "kB", "MB", "GB", "TB" };
	double d = (double)n;
	int i = 0;

	for (; d >= 1000 && i < 4; i++)
		d /= 1000;
	return xasprintf("%.4g%s", d, u[i]);
}

static int sure(const char *what)
{
	char a[16] = "";

	printf("WARNING! This will remove %s.\nAre you sure you want to continue? [y/N] ", what);
	fflush(stdout);
	return fgets(a, sizeof(a), stdin) && (a[0] == 'y' || a[0] == 'Y');
}

static long long store_room(void)
{
	long long all = 0;
	static const char *const dirs[] = { "images", "blobs/sha256" };

	for (int k = 0; k < 2; k++) {
		struct dirent *e;
		struct stat st;
		DIR *d = opendir(xasprintf("%s/%s", home(), dirs[k]));
		while (d && (e = readdir(d))) {
			const char *p = xasprintf("%s/%s/%s%s", home(), dirs[k], e->d_name, k ? "" : "/rootfs.ext4");
			if (*e->d_name != '.' && !lstat(p, &st))
				all += (long long)st.st_blocks * 512;
		}
		if (d)
			closedir(d);
	}
	return all;
}

static long long images_pruned(int all)
{
	struct list gone = { 0 };
	long long before = store_room();
	int n;
	struct image *x = images(&n);

	for (int i = 0; all && i < n; i++)
		if (!x[i].used)
			add(&gone, x[i].ref);
	if (image_helper(gone.n ? "rm" : "gc", &gone, 0))
		exit(1);
	if (gone.n)
		puts("Deleted Images:");
	for (int i = 0; i < gone.n; i++)
		printf("untagged: %s\n", gone.v[i]);
	return before - store_room();
}

int image_prune(int argc, char **argv)
{
	int all = 0, force = 0;
	const struct word_opt t[] = { { "all", 'a', &all, 0, 0 }, { "force", 'f', &force, 0, 0 }, { 0 } };

	if (word_options(argc, argv, t, "image prune [-a] [-f]").n)
		fail("usage: linoxs image prune [-a] [-f]");
	if (!force && !sure(all ? "all images of which there is no container or environment" :
			    "what is left of images that have no name any more"))
		return 0;
	printf("Total reclaimed space: %s\n", room(images_pruned(all)));
	return 0;
}

static long long volumes_pruned(int all)
{
	struct list names = { 0 };
	long long freed = 0;
	int any = 0;

	volume_names(&names);
	for (int i = 0; all && i < names.n; i++) {
		long long n = volume_room(names.v[i]);
		if (*volume_users(names.v[i]) || !volume_free(names.v[i]))
			continue;
		if (!any++)
			puts("Deleted Volumes:");
		if (volume_remove(names.v[i]))
			continue;
		puts(names.v[i]);
		freed += n;
	}
	return freed;
}

/* Every volume here has a name; docker takes those only with --all. */
int volume_prune(int argc, char **argv)
{
	int all = 0, force = 0;
	const struct word_opt t[] = { { "all", 'a', &all, 0, 0 }, { "force", 'f', &force, 0, 0 }, { 0 } };

	if (word_options(argc, argv, t, "volume prune [-a] [-f]").n)
		fail("usage: linoxs volume prune [-a] [-f]");
	if (!force && !sure(all ? "all volumes that no container or environment has" :
			    "volumes without a name (there are none here: see --all)"))
		return 0;
	printf("Total reclaimed space: %s\n", room(volumes_pruned(all)));
	return 0;
}

static const char *part(long long part, long long all)
{
	return xasprintf("%s (%lld%%)", room(part), all ? part * 100 / all : 0);
}

static int df(int argc, char **argv)
{
	const struct word_opt t[] = { { 0 } };
	struct list lines = { 0 }, envs = { 0 }, vols = { 0 };
	long long size = 0, idle = 0;
	int n, active = 0, count = 0;

	if (word_options(argc, argv, t, "system df").n)
		fail("usage: linoxs system df");
	add(&lines, "TYPE\tTOTAL\tACTIVE\tSIZE\tRECLAIMABLE");

	struct image *x = images(&n);
	for (int i = 0; i < n; i++) {
		int again = 0;
		for (int k = 0; k < i; k++)
			again |= !strcmp(x[k].id, x[i].id);
		if (again)
			continue;
		count++;
		active += x[i].used;
		size += x[i].size;
		idle += x[i].used ? 0 : x[i].size;
	}
	add(&lines, xasprintf("Images\t%d\t%d\t%s\t%s", count, active, room(size), part(idle, size)));

	env_names(&envs);
	for (int kind = 1; kind >= 0; kind--) {
		size = idle = active = count = 0;
		for (int i = 0; i < envs.n; i++) {
			if (is_container(envs.v[i]) != kind)
				continue;
			long long own = own_bytes(file_of(envs.v[i], "disk.ext4"));
			int up = is_up(envs.v[i]);
			count++;
			active += up;
			size += own;
			idle += up ? 0 : own;
		}
		/* An environment is there to be kept: nothing prunes it. */
		add(&lines, xasprintf("%s\t%d\t%d\t%s\t%s", kind ? "Containers" : "Environments", count, active,
				      room(size), kind ? part(idle, size) : "-"));
	}

	volume_names(&vols);
	size = idle = active = 0;
	for (int i = 0; i < vols.n; i++) {
		long long own = volume_room(vols.v[i]);
		int used = *volume_users(vols.v[i]) || !volume_free(vols.v[i]);
		active += used;
		size += own;
		idle += used ? 0 : own;
	}
	add(&lines, xasprintf("Local Volumes\t%d\t%d\t%s\t%s", vols.n, active, room(size), part(idle, size)));
	columns(&lines);
	return 0;
}

static int system_prune(int argc, char **argv)
{
	int all = 0, force = 0, vols = 0;
	const struct word_opt t[] = { { "all", 'a', &all, 0, 0 }, { "force", 'f', &force, 0, 0 },
		{ "volumes", 0, &vols, 0, 0 }, { 0 } };

	if (word_options(argc, argv, t, "system prune [-a] [-f] [--volumes]").n)
		fail("usage: linoxs system prune [-a] [-f] [--volumes]");
	if (!force && !sure(xasprintf("all containers that have stopped (not environments), and %s",
				      all ? "all images of which there is none left" :
				      "what is left of images without a name")))
		return 0;
	long long freed = containers_pruned();
	freed += volumes_pruned(0);	/* as docker: those with a name stay */
	freed += images_pruned(all);
	printf("Total reclaimed space: %s\n", room(freed));
	return 0;
}

int system_cmd(int argc, char **argv)
{
	if (argc && !strcmp(argv[0], "df"))
		return df(argc - 1, argv + 1);
	if (argc && !strcmp(argv[0], "prune"))
		return system_prune(argc - 1, argv + 1);
	if (argc && !strcmp(argv[0], "info"))
		return info_cmd(argc - 1, argv + 1);
	fail("usage: linoxs system df | info | prune [-a] [-f] [--volumes]");
}

const char *room_text(long long n)
{
	return room(n);
}

int version(int argc, char **argv)
{
	(void)argv;
	if (argc)
		fail("usage: linoxs version");
	puts("linoxs " LINOXS_VERSION);
	return 0;
}

/* docker info: what there is, and what it runs on */
static const char *const info_fields[][2] = {
	{ "Containers", "" }, { "ContainersRunning", "" }, { "ContainersPaused", "" },
	{ "ContainersStopped", "" }, { "Images", "" }, { "ServerVersion", "" }, { "Driver", "" },
	{ "KernelVersion", "" }, { "OperatingSystem", "" }, { "OSType", "" }, { "Architecture", "" },
	{ "NCPU", "" }, { "MemTotal", "" }, { "DockerRootDir", "" }, { "Name", "" }, { 0 },
};

/* "7.2.0-rc4" from the kernel image's banner */
static const char *kernel_version(void)
{
	char *k = find_file("LINOXS_KERNEL", "../uml-linoxs/linux.elf");
	int fd = k ? open(k, O_RDONLY) : -1;
	struct stat st;
	static char v[64] = "unknown";

	if (fd >= 0 && !fstat(fd, &st)) {
		char *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
		const char *w = "Linux version ";
		char *at = m == MAP_FAILED ? NULL : memmem(m, (size_t)st.st_size, w, strlen(w));

		if (at && at[strlen(w)] != '%') {
			at += strlen(w);
			size_t n = strcspn(at, " ");
			snprintf(v, sizeof(v), "%.*s", (int)(n < sizeof(v) ? n : sizeof(v) - 1), at);
		}
		if (m != MAP_FAILED)
			munmap(m, (size_t)st.st_size);
	}
	if (fd >= 0)
		close(fd);
	return v;
}

static const char *info_value(const void *of, size_t f, int full)
{
	const long long *n = of;
	char host[256] = "";
	int ncpu = 0;
	long long mem = 0;
	size_t len;

	(void)full;
	switch (f) {
	case 0: case 1: case 2: case 3: case 4:
		return xasprintf("%lld", n[f]);
	case 5: return "linoxs " LINOXS_VERSION;
	case 6: return "ext4";
	case 7: return kernel_version();
	case 8: return "linoxs (User-mode Linux under macOS Hypervisor.framework)";
	case 9: return "linux";
	case 10: return "aarch64";
	case 11: len = sizeof(ncpu); sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0); return xasprintf("%d", ncpu);
	case 12: len = sizeof(mem); sysctlbyname("hw.memsize", &mem, &len, NULL, 0); return xasprintf("%lld", mem);
	case 13: return home();
	case 14: gethostname(host, sizeof(host)); return strdup(host);
	}
	return "";
}

int info_cmd(int argc, char **argv)
{
	const char *format = NULL;
	const struct word_opt t[] = { { "format", 'f', 0, &format, 0 }, { 0 } };
	struct list envs = { 0 };
	long long n[5] = { 0 };
	int ni;

	if (word_options(argc, argv, t, "info [-f FORMAT]").n)
		fail("usage: linoxs info [-f FORMAT]");
	env_names(&envs);
	for (int i = 0; i < envs.n; i++) {
		if (!is_container(envs.v[i]))
			continue;
		n[0]++;
		if (is_paused(envs.v[i]))
			n[2]++;
		else if (is_up(envs.v[i]))
			n[1]++;
		else
			n[3]++;
	}
	struct image *x = images(&ni);
	for (int i = 0; i < ni; i++) {
		int again = 0;
		for (int k = 0; k < i; k++)
			again |= !strcmp(x[k].id, x[i].id);
		n[4] += !again;
	}
	if (format) {
		if (!strcmp(format, "json") || !strcmp(format, "{{json .}}")) {
			struct buf b = { 0 };
			puts_(&b, "{");
			for (size_t f = 0; info_fields[f][0]; f++) {
				const char *v = info_value(n, f, 0);
				int num = f <= 4 || f == 11 || f == 12;
				puts_(&b, xasprintf("%s\"%s\":%s%s%s", f ? "," : "", info_fields[f][0], num ? "" : "\"", v, num ? "" : "\""));
			}
			puts(xasprintf("%s}", b.s));
			return 0;
		}
		puts(fill_in(format, info_fields, info_value, n, 0));
		return 0;
	}
	printf("Client:\n Version:    %s\n Context:    default\n\nServer:\n", LINOXS_VERSION);
	printf(" Containers: %lld\n  Running: %lld\n  Paused: %lld\n  Stopped: %lld\n Images: %lld\n",
	       n[0], n[1], n[2], n[3], n[4]);
	for (size_t f = 5; info_fields[f][0]; f++) {
		static const char *const label[] = {
			[5] = "Server Version", [6] = "Storage Driver", [7] = "Kernel Version",
			[8] = "Operating System", [9] = "OSType", [10] = "Architecture", [11] = "CPUs",
			[12] = "Total Memory", [13] = "Root Dir", [14] = "Name",
		};
		const char *v = info_value(n, f, 0);
		if (f == 12)
			v = room(atoll(v));
		printf(" %s: %s\n", label[f], v);
	}
	return 0;
}

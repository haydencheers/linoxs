// SPDX-License-Identifier: GPL-2.0
/*
 * Named volumes (decision 0010): storage with a name of its own, which
 * outlives the environments and runs that use it.
 *
 *   LINOXS_HOME/volumes/NAME/
 *     disk.ext4   its filesystem, a sparse file; attached as /dev/ubdb, ...
 *     lock        held (flock) by the VM that uses it, and what belongs to
 *                 that VM: two kernels must never mount one disk. macOS
 *                 lets go of it when the last of them is gone, however it
 *                 ended.
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cli.h"

#define DEFAULT_SIZE "100G"	/* a limit; the file grows as it is used */
#define MAX_VOLUMES 15		/* the kernel has 16 disks, / is one */

static char *vol_file(const char *name, const char *file)
{
	return xasprintf("%s/volumes/%s%s%s", home(), name, *file ? "/" : "", file);
}

static void check_name(const char *n)
{
	if (!good_name(n) || !strcmp(n, "tmpfs"))
		fail("volume %s: a name has letters, digits, '_', '.' and '-', and starts with a letter or digit; "
		     "a directory of the Mac is written with a '/', as ./data", n);
}

static int exists(const char *n)
{
	return !access(vol_file(n, "disk.ext4"), F_OK);
}

static char *making;

static void remove_files(const char *dir)
{
	unlink(xasprintf("%s/disk.ext4", dir));
	unlink(xasprintf("%s/lock", dir));
	if (rmdir(dir))
		fail("%s: %s", dir, strerror(errno));
}

static void unmake(void)
{
	char *d = making;

	making = NULL;
	if (d)
		remove_files(d);
}

/* Make NAME unless it is there. */
void volume_make(const char *name, const char *size)
{
	check_name(name);
	if (exists(name))
		return;
	mkdir(xasprintf("%s/volumes", home()), 0755);
	char *tmp = xasprintf("%s/volumes/.new-%d", home(), (int)getpid());
	if (mkdir(tmp, 0700))
		fail("%s: %s", tmp, strerror(errno));
	if (!making)
		atexit(unmake);
	making = tmp;
	char *disk = xasprintf("%s/disk.ext4", tmp);
	int fd = open(disk, O_RDWR | O_CREAT | O_EXCL, 0600);
	if (fd < 0 || ftruncate(fd, (off_t)size_option(size ? size : DEFAULT_SIZE, 64 << 20)) || close(fd))
		fail("%s: %s", disk, strerror(errno));
	prepare_disk("--volume", disk);
	if (renamex_np(tmp, vol_file(name, ""), RENAME_EXCL)) {
		if (errno != EEXIST)
			fail("volume %s: %s", name, strerror(errno));
		unmake();	/* someone else was faster */
	}
	making = NULL;
}

/* NAME's lock, or -1 if it is in use or gone. It stays open over exec. */
static int vol_lock(const char *name, int wait_ms)
{
	char *path = vol_file(name, "lock");
	struct stat a, b;
	int fd = open(path, O_RDWR | O_CREAT, 0600);

	if (fd < 0)
		return -1;
	/* A VM that has just ended may hold it for a moment. */
	while (flock(fd, LOCK_EX | LOCK_NB)) {
		if (wait_ms <= 0) {
			close(fd);
			return -1;
		}
		usleep(10000);
		wait_ms -= 10;
	}
	/* Removed meanwhile, and perhaps made anew? Then this is not it. */
	if (fstat(fd, &a) || stat(path, &b) || a.st_ino != b.st_ino) {
		close(fd);
		return -1;
	}
	return fd;
}

/* Is this, in volumes()'s form, a named volume? Others start with '/'. */
int is_named(const char *vol)
{
	return vol[0] != '/' && strncmp(vol, "tmpfs:", 6);
}

/*
 * Take the named volumes in VOLS, which is volumes()'s result: make those
 * that are missing, lock them, put their disks on the kernel command line,
 * and replace their names with "@DEVICE", as init takes them. LOCKS gets
 * the open locks, which the VM must inherit.
 */
void attach_volumes(struct list *vols, struct buf *cmd, struct locks *locks)
{
	const char *names[MAX_VOLUMES];

	locks->n = 0;
	for (int i = 0; i < vols->n; i++) {
		char *name = strdup(vols->v[i]), *rest;
		int k;

		if (!is_named(name))
			continue;
		rest = strchr(name, ':');
		*rest++ = 0;
		for (k = 0; k < locks->n && strcmp(names[k], name); k++)
			;
		if (k == locks->n) {
			if (k == MAX_VOLUMES)
				fail("more than %d named volumes", MAX_VOLUMES);
			volume_make(name, NULL);
			locks->fd[k] = vol_lock(name, 1000);
			if (locks->fd[k] < 0)
				fail("volume %s is in use by another environment or run; "
				     "only one at a time can have it", name);
			names[k] = name;
			locks->n++;
			puts_(cmd, xasprintf(" ubd%dd=%s", k + 1, vol_file(name, "disk.ext4")));
		}
		vols->v[i] = xasprintf("@/dev/ubd%c:%s", 'b' + k, rest);
	}
}

static int by_name(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int vol_create(int argc, char **argv)
{
	const char *name = NULL, *size = NULL;

	for (int i = 0; i < argc; i++) {
		if (!strncmp(argv[i], "--size=", 7))
			size = argv[i] + 7;
		else if (!strcmp(argv[i], "--size") && i + 1 < argc)
			size = argv[++i];
		else if (argv[i][0] == '-' || name)
			fail("usage: linoxs volume create [--size SIZE] NAME");
		else
			name = argv[i];
	}
	if (!name)
		fail("usage: linoxs volume create [--size SIZE] NAME");
	check_name(name);
	if (size && exists(name))
		fail("volume %s already exists, and its size cannot be changed", name);
	volume_make(name, size);
	puts(name);
	return 0;
}

void volume_names(struct list *names)
{
	struct dirent *e;
	DIR *d = opendir(xasprintf("%s/volumes", home()));

	while (d && (e = readdir(d)))
		if (good_name(e->d_name) && exists(e->d_name))
			add(names, strdup(e->d_name));
	if (d)
		closedir(d);
	if (names->n)
		qsort(names->v, (size_t)names->n, sizeof(*names->v), by_name);
}

long long volume_room(const char *name)
{
	return own_bytes(vol_file(name, "disk.ext4"));
}

int volume_free(const char *name)
{
	int l = vol_lock(name, 0);

	if (l >= 0)
		close(l);
	return l >= 0;
}

int volume_remove(const char *name)
{
	static int nth;
	int l = vol_lock(name, 1000);

	if (l < 0)
		fail("volume %s is in use", name);
	/* Out of sight first, so that no run can find half of it. */
	char *old = xasprintf("%s/volumes/.old-%d-%d", home(), (int)getpid(), nth++);
	if (rename(vol_file(name, ""), old))
		fail("volume %s: %s", name, strerror(errno));
	remove_files(old);
	close(l);
	return 0;
}

static int vol_ls(int argc, char **argv)
{
	int quiet = argc == 1 && (!strcmp(argv[0], "-q") || !strcmp(argv[0], "--quiet"));
	struct list names = { 0 };

	if (argc > quiet)
		fail("usage: linoxs volume ls [-q]");
	volume_names(&names);
	if (!quiet)
		printf("%-28s %-8s %8s  %s\n", "NAME", "STATUS", "DISK", "ENVIRONMENTS");
	for (int i = 0; i < names.n; i++) {
		const char *n = names.v[i];
		if (quiet) {
			puts(n);
			continue;
		}
		printf("%-28s %-8s %8s  %s\n", n, volume_free(n) ? "free" : "in use",
		       size_text(volume_room(n)), volume_users(n));
	}
	return 0;
}

static int vol_rm(int argc, char **argv)
{
	if (!argc || argv[0][0] == '-')
		fail("usage: linoxs volume rm NAME...");
	for (int i = 0; i < argc; i++) {
		check_name(argv[i]);
		if (!exists(argv[i]))
			fail("there is no volume %s", argv[i]);
		const char *users = volume_users(argv[i]);
		if (*users)
			fail("volume %s belongs to the environment %s (linoxs rm it first)", argv[i], users);
	}
	for (int i = 0; i < argc; i++) {
		if (volume_remove(argv[i]))
			return 1;
		puts(argv[i]);
	}
	return 0;
}

int volume_cmd(int argc, char **argv)
{
	if (argc && !strcmp(argv[0], "create"))
		return vol_create(argc - 1, argv + 1);
	if (argc && (!strcmp(argv[0], "ls") || !strcmp(argv[0], "list")))
		return vol_ls(argc - 1, argv + 1);
	if (argc && (!strcmp(argv[0], "rm") || !strcmp(argv[0], "remove")))
		return vol_rm(argc - 1, argv + 1);
	if (argc && !strcmp(argv[0], "prune"))
		return volume_prune(argc - 1, argv + 1);
	fail("usage: linoxs volume create [--size SIZE] NAME | ls [-q] | rm NAME... | prune [-a] [-f]");
}

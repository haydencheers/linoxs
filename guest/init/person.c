// SPDX-License-Identifier: GPL-2.0
/*
 * An environment's ordinary user (decision 0008), made when a program is first
 * to run as them. Not with useradd, which many images do not have.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "init.h"

/* Has FILE a line whose field N (from 0) is WORD? */
static int has(const char *file, int n, const char *word)
{
	char line[4096];
	int yes = 0;
	FILE *f = fopen(file, "re");

	while (f && !yes && fgets(line, sizeof(line), f)) {
		char *p = line;
		for (int i = 0; i < n && p; i++)
			p = (p = strchr(p, ':')) ? p + 1 : NULL;
		yes = p && strcspn(p, ":\n") == strlen(word) && !strncmp(p, word, strlen(word));
	}
	if (f)
		fclose(f);
	return yes;
}

static int group_of(const char *name, unsigned *gid)
{
	char line[4096];
	size_t len = strlen(name);
	int yes = 0;
	FILE *f = fopen("/etc/group", "re");

	while (f && !yes && fgets(line, sizeof(line), f)) {
		char *p = strchr(line, ':');
		yes = p && (size_t)(p - line) == len && !strncmp(line, name, len) &&
		      (p = strchr(p + 1, ':')) && sscanf(p + 1, "%u", gid) == 1;
	}
	if (f)
		fclose(f);
	return yes;
}

/* Add LINE to FILE, which may not end with a line break. With MUST, also if
 * there is no such file. */
static int append(const char *file, const char *line, int must)
{
	char last = '\n', *out;
	int fd = open(file, O_RDWR | O_APPEND | O_CLOEXEC | (must ? O_CREAT : 0), 0644);

	if (fd < 0)
		return !must && errno == ENOENT ? 0 : -1;
	if (lseek(fd, -1, SEEK_END) >= 0)
		(void)!read(fd, &last, 1);
	int n = asprintf(&out, "%s%s\n", last == '\n' ? "" : "\n", line);
	int bad = n < 0 || write(fd, out, (size_t)n) != n;
	if (n >= 0)
		free(out);
	return close(fd) || bad ? -1 : 0;
}

/* A new home's first files: /etc/skel's. Best effort: a home without is one. */
static void skeleton(const char *from, const char *to, uid_t uid, gid_t gid)
{
	DIR *d = opendir(from);
	struct dirent *e;

	while (d && (e = readdir(d))) {
		char a[512], b[512], buf[8192];
		struct stat st;

		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		if (snprintf(a, sizeof(a), "%s/%s", from, e->d_name) >= (int)sizeof(a) ||
		    snprintf(b, sizeof(b), "%s/%s", to, e->d_name) >= (int)sizeof(b) || lstat(a, &st))
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (!mkdir(b, st.st_mode & 0777))
				skeleton(a, b, uid, gid);
		} else if (S_ISLNK(st.st_mode)) {
			ssize_t n = readlink(a, buf, sizeof(buf) - 1);
			if (n < 0)
				continue;
			buf[n] = 0;
			(void)!symlink(buf, b);
		} else if (S_ISREG(st.st_mode)) {
			int in = open(a, O_RDONLY | O_CLOEXEC);
			int out = open(b, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 0777);
			ssize_t n;
			while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof(buf))) > 0 && write(out, buf, (size_t)n) == n)
				;
			if (in >= 0)
				close(in);
			if (out >= 0)
				close(out);
		}
		(void)!lchown(b, uid, gid);
	}
	if (d)
		closedir(d);
}

/* See that there is the user of SPEC, NAME:UID. If that fails, looking them up
 * says that they are not there. */
void make_person(const char *spec)
{
	struct flock lock = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
	char name[33], num[16], gnum[16], line[256], home[64];
	const char *colon = strchr(spec, ':');
	unsigned uid = colon ? (unsigned)strtoul(colon + 1, NULL, 10) : 0, gid;
	mode_t mask;

	if (!uid || colon == spec || colon - spec >= (long)sizeof(name))
		return;
	snprintf(name, sizeof(name), "%.*s", (int)(colon - spec), spec);
	if (has("/etc/passwd", 0, name))
		return;

	/* What useradd and the others lock too. Several programs may start at once. */
	int fd = open("/etc/.pwd.lock", O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	fcntl(fd, F_SETLKW, &lock);
	mask = umask(022);
	if (has("/etc/passwd", 0, name))
		goto out;

	/* The Mac's number, so that shared folders are theirs; or the next free */
	snprintf(num, sizeof(num), "%u", uid);
	for (unsigned n = 1000; has("/etc/passwd", 2, num); n++)
		snprintf(num, sizeof(num), "%u", uid = n);
	if (!group_of(name, &gid)) {
		gid = uid;
		snprintf(gnum, sizeof(gnum), "%u", gid);
		for (unsigned n = 1000; has("/etc/group", 2, gnum); n++)
			snprintf(gnum, sizeof(gnum), "%u", gid = n);
		snprintf(line, sizeof(line), "%s:x:%u:", name, gid);
		if (append("/etc/group", line, 1))
			goto out;
		snprintf(line, sizeof(line), "%s:!::", name);
		append("/etc/gshadow", line, 0);
	}
	/* no password: root, or sudo, which asks for none. Not "!", which also
	 * shuts out SSH keys where sshd has no PAM (Alpine). */
	if (!has("/etc/shadow", 0, name)) {
		snprintf(line, sizeof(line), "%s:*:20000:0:99999:7:::", name);
		append("/etc/shadow", line, 0);
	}
	/* for containers inside, as useradd does */
	snprintf(line, sizeof(line), "%s:100000:65536", name);
	if (!has("/etc/subuid", 0, name) && !has("/etc/subuid", 1, "100000"))
		append("/etc/subuid", line, 0);
	if (!has("/etc/subgid", 0, name) && !has("/etc/subgid", 1, "100000"))
		append("/etc/subgid", line, 0);

	if (!mkdir("/etc/sudoers.d", 0750) || errno == EEXIST) {
		int s = open("/etc/sudoers.d/linoxs", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0440);
		if (s >= 0) {
			dprintf(s, "%s ALL=(ALL:ALL) NOPASSWD: ALL\n", name);
			close(s);
		}
	}

	mkdir("/home", 0755);
	snprintf(home, sizeof(home), "/home/%s", name);
	if (!mkdir(home, 0755)) {
		skeleton("/etc/skel", home, uid, gid);
		(void)!chown(home, uid, gid);
	}
	/* last: who finds this line finds all the rest */
	snprintf(line, sizeof(line), "%s:x:%u:%u::%s:%s", name, uid, gid, home,
		 access("/bin/bash", X_OK) ? "/bin/sh" : "/bin/bash");
	append("/etc/passwd", line, 1);
out:
	umask(mask);
	close(fd);
}

/*
 * --mac-files: ~/Mac, a link to the Mac's home folder, which is at its own
 * path (decision 0024). Only if nothing of that name is there: what the
 * person made stays as it is. Best effort.
 */
void person_mac_link(const char *spec)
{
	const char *mac = getenv("LINOXS_MAC"), *colon = strchr(spec, ':');
	char home[64], link[96];
	struct stat st, there;

	if (!mac || !*mac || !colon || colon == spec || colon - spec > 32)
		return;
	snprintf(home, sizeof(home), "/home/%.*s", (int)(colon - spec), spec);
	snprintf(link, sizeof(link), "%s/Mac", home);
	if (stat(home, &st) || !S_ISDIR(st.st_mode) || !lstat(link, &there))
		return;
	char **m = decode_list(mac);
	if (m[0] && !symlink(m[0], link))
		(void)!lchown(link, st.st_uid, st.st_gid);
}

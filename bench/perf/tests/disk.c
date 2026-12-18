// SPDX-License-Identifier: GPL-2.0
/* disk PREFIX DIR: file operations in DIR. Reads are of data just written,
 * so they come from a cache: this measures the path to it, not the SSD. */
#define _GNU_SOURCE
#include "lib.h"
#include <fcntl.h>
#include <sys/stat.h>

static const char *pre;
static void out(const char *n, double v, const char *u, const char *b)
{
	char s[96];
	snprintf(s, sizeof(s), "%s_%s", pre, n);
	metric(s, v, u, b);
}

int main(int argc, char **argv)
{
	enum { MB = 512, FILES = 3000, RND = 30000 };
	static char buf[1 << 20];
	char p[4096];
	double t;
	int i;

	if (argc != 3)
		return 2;
	pre = argv[1];
	if (chdir(argv[2]))
		die(argv[2]);
	for (i = 0; i < (int)sizeof(buf); i++)
		buf[i] = i * 7 + (i >> 9);
	int fd = open("big", O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		die("big");
	t = now();
	for (i = 0; i < MB; i++)
		if (write(fd, buf, sizeof(buf)) != sizeof(buf))
			die("write");
	if (fsync(fd))
		die("fsync");
	out("write", MB * 1.048576 / (now() - t), "MB/s", "up");
	lseek(fd, 0, SEEK_SET);
	t = now();
	for (i = 0; i < MB; i++)
		if (read(fd, buf, sizeof(buf)) != sizeof(buf))
			die("read");
	out("read", MB * 1.048576 / (now() - t), "MB/s", "up");
	unsigned r = 1;
	t = now();
	for (i = 0; i < RND; i++) {
		r = r * 1103515245 + 12345;
		if (pread(fd, buf, 4096, (off_t)((r >> 8) % (MB * 256)) * 4096) != 4096)
			die("pread");
	}
	out("random_read_4k", RND / (now() - t), "op/s", "up");
	t = now();
	for (i = 0; i < 300; i++) {
		r = r * 1103515245 + 12345;
		if (pwrite(fd, buf, 4096, (off_t)((r >> 8) % (MB * 256)) * 4096) != 4096 || fsync(fd))
			die("pwrite");
	}
	out("write_4k_fsync", 300 / (now() - t), "op/s", "up");
	close(fd);
	unlink("big");

	if (mkdir("many", 0755))
		die("many");
	t = now();
	for (i = 0; i < FILES; i++) {
		snprintf(p, sizeof(p), "many/%d", i);
		fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (fd < 0 || write(fd, buf, 2000) != 2000 || close(fd))
			die(p);
	}
	out("create_small", FILES / (now() - t), "files/s", "up");
	struct stat st;
	t = now();
	for (i = 0; i < FILES * 3; i++) {
		snprintf(p, sizeof(p), "many/%d", i % FILES);
		if (stat(p, &st))
			die(p);
	}
	out("stat", FILES * 3 / (now() - t), "op/s", "up");
	t = now();
	for (i = 0; i < FILES; i++) {
		snprintf(p, sizeof(p), "many/%d", i);
		fd = open(p, O_RDONLY);
		if (fd < 0 || read(fd, buf, 4096) != 2000 || close(fd))
			die(p);
	}
	out("read_small", FILES / (now() - t), "files/s", "up");
	t = now();
	for (i = 0; i < FILES; i++) {
		snprintf(p, sizeof(p), "many/%d", i);
		if (unlink(p))
			die(p);
	}
	out("delete_small", FILES / (now() - t), "files/s", "up");
	rmdir("many");
	return 0;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * The machine's GPU, /dev/dri/renderD128: a virtio-gpu, whose other end on
 * the Mac is linoxs-gpu (gpu/device.c). It is there from the first program
 * that wants it, so that a machine without such programs does not pay for it.
 * If linoxs-gpu ends, the kernel takes the device away, and the next program
 * gets a new one.
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include "init.h"

#define ADD "/sys/module/virtio_uml/parameters/device"

static int node(void)
{
	glob_t g = { 0 };
	int have = !glob("/dev/dri/renderD*", 0, NULL, &g);

	/* For everyone, as for a desktop's user elsewhere: there is no udev */
	for (size_t i = 0; i < g.gl_pathc; i++)
		if (chmod(g.gl_pathv[i], 0666))
			have = 0;
	globfree(&g);
	return have;
}

/* As root. Returns whether there is one. Takes a moment the first time. */
int gpu_node(void)
{
	static const char what[] = "linoxs-gpu:16";	/* VIRTIO_ID_GPU */
	int fd = open(ADD, O_WRONLY | O_CLOEXEC), have;

	if (fd < 0)
		return node();
	flock(fd, LOCK_EX);	/* two programs at once: one device */
	have = node();
	if (!have) {
		if (write(fd, what, strlen(what)) < 0)
			fprintf(stderr, "linoxs: cannot add the GPU: %s\n", strerror(errno));
		have = node();
	}
	close(fd);
	return have;
}

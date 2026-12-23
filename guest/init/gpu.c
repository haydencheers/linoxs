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
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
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

/* The node's device number, by which programs are told of it; 0: none */
uint64_t gpu_number(void)
{
	glob_t g = { 0 };
	struct stat st = { 0 };

	if (!glob("/dev/dri/renderD*", 0, NULL, &g) && stat(g.gl_pathv[0], &st))
		st.st_rdev = 0;
	globfree(&g);
	return st.st_rdev;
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

/* ---- browsers: Chromium, Firefox, and what is built on them ---- */

static int has_pak(const char *dir)
{
	char at[PATH_MAX + 32];

	snprintf(at, sizeof(at), "%s/chrome_100_percent.pak", dir);
	return !access(at, F_OK);
}

static int has_xul(const char *dir)
{
	char at[PATH_MAX + 32];

	snprintf(at, sizeof(at), "%s/libxul.so", dir);
	return !access(at, F_OK);
}

/* It is by its files: beside the program (/opt/google/chrome), one above it
 * (/usr/share/code/bin/code), or, if it is a script, where its name is */
static int is_with(const char *prog, int (*has)(const char *dir))
{
	static const char *const homes[] = { "/usr/lib", "/usr/lib64", "/usr/share", "/opt" };
	const char *path = getenv("PATH"), *name = strrchr(prog, '/');
	char at[PATH_MAX], real[PATH_MAX] = "", *slash;

	name = name ? name + 1 : prog;
	if (name != prog)
		(void)!realpath(prog, real);
	for (const char *p = path ? path : "/usr/local/bin:/usr/bin:/bin"; name == prog && p; p = strchr(p, ':') ? strchr(p, ':') + 1 : NULL) {
		snprintf(at, sizeof(at), "%.*s/%s", (int)strcspn(p, ":"), p, prog);
		if (!access(at, X_OK) && realpath(at, real))
			break;
		*real = 0;
	}
	if (!*real)
		return 0;
	for (int up = 0; up < 2 && (slash = strrchr(real, '/')) && slash != real; up++) {
		*slash = 0;
		if (has(real))
			return 1;
	}
	for (size_t i = 0; i < sizeof(homes) / sizeof(*homes); i++) {
		snprintf(at, sizeof(at), "%s/%s", homes[i], name);
		if (has(at))
			return 1;
	}
	return 0;
}

/*
 * Firefox wants OpenGL 3 for that. Zink says 2.1, as the Mac's driver has no
 * transform feedback; all else of 3.3 is there. Firefox puts pages together
 * without that one, so Zink is told to say 3.3. What it costs: a WebGL 2 page
 * that uses transform feedback gets zeros and an error. LINOXS_OPENGL=cpu, or
 * a version of the user's own, turns it off.
 */
static void firefox_env(void)
{
	const char *gl = getenv("LINOXS_OPENGL");

	if ((gl && !strcmp(gl, "cpu")) || getenv("MESA_GL_VERSION_OVERRIDE") || !has_venus())
		return;
	setenv("LIBGL_ALWAYS_SOFTWARE", "0", 1);
	setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 0);
	setenv("MESA_GL_VERSION_OVERRIDE", "3.3", 1);
	setenv("MESA_GLES_VERSION_OVERRIDE", "3.0", 1);
}

/*
 * Chromium puts its pages together on the GPU if it draws with Vulkan, as the
 * OpenGL that we have there is too old for it, and it can be told so only on
 * its command line. Its buffers come from Mesa's GBM, which makes them
 * through Zink. Not for other programs: their OpenGL is better on the CPU
 * (windows.c, gl_on_gpu). Called in the process that is to be the program,
 * with its environment. Flags of the user's own about this win.
 */
char **browser_words(char **argv)
{
	static const char *const theirs[] = { "--use-angle", "--use-gl", "--disable-gpu", "--ozone-platform=x11" };
	int n = 0;

	if (!argv[0])
		return argv;
	if (is_with(argv[0], has_xul))
		firefox_env();
	if (!is_with(argv[0], has_pak))
		return argv;
	for (; argv[n]; n++)
		for (size_t i = 0; i < sizeof(theirs) / sizeof(*theirs); i++)
			if (!strncmp(argv[n], theirs[i], strlen(theirs[i])))
				return argv;
	char **v = calloc((size_t)n + 2, sizeof(*v));
	if (!v)
		return argv;
	v[0] = argv[0];
	v[1] = "--use-angle=vulkan";
	memcpy(v + 2, argv + 1, (size_t)(n - 1) * sizeof(*v));
	setenv("LIBGL_ALWAYS_SOFTWARE", "0", 1);
	setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 0);
	return v;
}

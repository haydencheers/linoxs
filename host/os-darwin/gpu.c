// SPDX-License-Identifier: GPL-2.0
/*
 * The GPU as a virtio device (docs/gpu.md): the kernel's virtio_uml driver
 * connects to a socket named "linoxs-gpu", which is not one in the file
 * system but a linoxs-gpu process started for it. It gets the machine's
 * memory over that socket. It ends when the socket closes, which is when the
 * kernel gives the device up or this process ends.
 */
#include <crt_externs.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include "internal.h"

/* Where Homebrew's mesa has its Vulkan driver on Metal */
#define GPU_DRIVER "/opt/homebrew/opt/mesa/lib/libvulkan_kosmickrisp.dylib"

int linoxs_gpu_start(void)
{
	static pid_t last;
	char exe[PATH_MAX], fd[16], *slash;
	uint32_t size = sizeof(exe);
	const char *driver = getenv("LINOXS_GPU_DRIVER");
	posix_spawn_file_actions_t f;
	posix_spawnattr_t a;
	sigset_t all, none;
	int s[2], err;

	if (last && waitpid(last, NULL, WNOHANG))
		last = 0;
	if (_NSGetExecutablePath(exe, &size) || !(slash = strrchr(exe, '/')))
		return -LINUX_ENOENT;
	snprintf(slash + 1, sizeof(exe) - (size_t)(slash + 1 - exe), "linoxs-gpu");
	if (!driver || !*driver)
		driver = GPU_DRIVER;
	if (access(exe, X_OK) || access(driver, R_OK))
		return -LINUX_ENOENT;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, s))
		return NEG_ERRNO();
	fcntl(s[0], F_SETFD, FD_CLOEXEC);
	/* If it dies, the machine loses its GPU, no more */
	setsockopt(s[0], SOL_SOCKET, SO_NOSIGPIPE, &(int){ 1 }, sizeof(int));
	snprintf(fd, sizeof(fd), "%d", 3);
	char *argv[] = { exe, "--device", fd, (char *)driver, NULL };

	sigfillset(&all);
	sigemptyset(&none);
	posix_spawn_file_actions_init(&f);
	posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&f, 2, 1);
	posix_spawn_file_actions_addinherit_np(&f, 2);
	if (s[1] == 3)
		posix_spawn_file_actions_addinherit_np(&f, 3);
	else
		posix_spawn_file_actions_adddup2(&f, s[1], 3);
	posix_spawnattr_init(&a);
	posix_spawnattr_setsigmask(&a, &none);
	posix_spawnattr_setsigdefault(&a, &all);
	posix_spawnattr_setflags(&a, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
	err = posix_spawn(&last, exe, &f, &a, argv, *_NSGetEnviron());
	posix_spawn_file_actions_destroy(&f);
	posix_spawnattr_destroy(&a);
	close(s[1]);
	if (err) {
		close(s[0]);
		return -linoxs_errno(err);
	}
	return s[0];
}

// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-gpu draws for the programs that use the GPU. It is started for the
 * first of them, and talks to the relay through us, as the channel is ours.
 */
#import "window.h"
#include <mach-o/dyld.h>
#include <spawn.h>
#include <sys/socket.h>

extern char **environ;

static NSMutableIndexSet *ours;		/* clients. Reader thread, and @synchronized */
static int gpu = -1;

static int take(int fd, void *to, size_t n)
{
	for (size_t at = 0; at < n;) {
		ssize_t r = read(fd, (char *)to + at, n - at);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		at += (size_t)r;
	}
	return 0;
}

static void from_gpu(int fd, pid_t pid)
{
	uint8_t *b = malloc(WIN_MAX);
	struct win_frame f;

	while (b && !take(fd, &f, sizeof(f)) && f.len <= WIN_MAX && !take(fd, b, f.len))
		channel_send(f.type, f.id, f.arg, b, f.len);
	waitpid(pid, NULL, 0);
	/* Its clients cannot go on; new ones get a new one */
	@synchronized(NSNull.null) {
		[ours enumerateIndexesUsingBlock:^(NSUInteger i, BOOL *stop) {
			channel_send(W_GONE, (uint32_t)i, 0, NULL, 0);
		}];
		[ours removeAllIndexes];
		channel_send(W_CLOSE, W_GPU_IDS, 0, NULL, 0);
		if (gpu == fd)
			gpu = -1;
		close(fd);
	}
	free(b);
}

static void start(void)
{
	char self[4096], mem[16];
	uint32_t size = sizeof(self);
	NSString *cmd = app_info()[@"LinoxsCommand"];
	const char *driver = getenv("LINOXS_GPU_DRIVER");
	int s[2];
	pid_t pid;

	if (_NSGetExecutablePath(self, &size) || socketpair(AF_UNIX, SOCK_STREAM, 0, s))
		return;
	NSString *exe = [(cmd ?: @(self)).stringByDeletingLastPathComponent stringByAppendingString:@"/linoxs-gpu"];
	for (int i = 0; i < 2; i++)
		for (int k = SO_SNDBUF; k; k = k == SO_SNDBUF ? SO_RCVBUF : 0)
			setsockopt(s[i], SOL_SOCKET, k, &(int){ 1 << 20 }, sizeof(int));
	snprintf(mem, sizeof(mem), "%d", memory_fd);
	const char *argv[] = { exe.fileSystemRepresentation, mem, driver ?: GPU_DRIVER, NULL };
	posix_spawn_file_actions_t f;
	posix_spawnattr_t at;
	posix_spawn_file_actions_init(&f);
	posix_spawn_file_actions_adddup2(&f, s[1], 0);
	posix_spawn_file_actions_adddup2(&f, s[1], 1);
	posix_spawn_file_actions_addinherit_np(&f, 2);
	posix_spawn_file_actions_addinherit_np(&f, memory_fd);
	posix_spawnattr_init(&at);
	posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
	int e = posix_spawn(&pid, argv[0], &f, &at, (char **)argv, environ);
	close(s[1]);
	if (e) {
		fprintf(stderr, "linoxs: %s: %s\n", argv[0], strerror(e));
		close(s[0]);
		return;
	}
	int fd = gpu = s[0];
	[NSThread detachNewThreadWithBlock:^{ from_gpu(fd, pid); }];
}

BOOL gpu_frame(const struct win_frame *f, const uint8_t *p)
{
	BOOL memory = f->type == W_MEMORY && (f->id & W_GPU_IDS) == W_GPU_IDS;

	if (f->type != W_GPU && f->type != W_DATA && f->type != W_GONE && !memory)
		return NO;
	@synchronized(NSNull.null) {
		if (f->type == W_GPU) {
			if (gpu < 0)
				start();
			if (gpu < 0) {
				channel_send(W_GONE, f->id, 0, NULL, 0);
				return YES;
			}
			if (!ours)
				ours = [NSMutableIndexSet new];
			[ours addIndex:f->id];
		} else if (!memory && ![ours containsIndex:f->id]) {
			return NO;
		}
		if (f->type == W_GONE)
			[ours removeIndex:f->id];
		struct iovec v[2] = { { (void *)f, sizeof(*f) }, { (void *)p, f->len } };
		for (int i = 0; gpu >= 0 && i < 2; i++)
			for (size_t at = 0; at < v[i].iov_len;) {
				ssize_t n = write(gpu, (char *)v[i].iov_base + at, v[i].iov_len - at);
				if (n < 0 && errno == EINTR)
					continue;
				if (n <= 0)
					return YES;	/* from_gpu sees the end */
				at += (size_t)n;
			}
	}
	return YES;
}

// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-gpu MEMORY DRIVER: the drawing commands of Linux programs, on the
 * Mac's GPU (decision 0014). Started by linoxs-window. Standard input and
 * output are the channel to the relay in the machine (guest/init/windows.h),
 * MEMORY a descriptor of the machine's memory, DRIVER a Vulkan driver.
 *
 * Each client is a connection of Mesa's Venus driver, which thinks that this
 * is virgl_test_server: vtest_protocol.h. Most commands do not come this way
 * but through memory that both sides see, which virglrenderer/ reads.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sandbox.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../guest/init/windows.h"
#include "gpu.h"
#include "venus/vkr_renderer.h"
#include "virglrenderer_hw.h"
#include "vtest_protocol.h"

#define TIMELINES 64

static int memory_fd;

/* ---- to the machine ---- */

static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;

static void put(const void *p, size_t n)
{
	while (n) {
		ssize_t r = write(1, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			exit(0);	/* the machine has gone */
		p = (const char *)p + r;
		n -= (size_t)r;
	}
}

static void frame(uint32_t type, uint32_t id, uint32_t arg, const void *p, size_t len)
{
	struct win_frame f = { type, id, arg, (uint32_t)len };

	pthread_mutex_lock(&out_lock);
	put(&f, sizeof(f));
	put(p, len);
	pthread_mutex_unlock(&out_lock);
}

/* Ids of descriptors that we ask the relay for */
static uint32_t new_id(void)
{
	static _Atomic uint32_t last;

	return W_GPU_IDS | (++last & ~W_GPU_IDS);	/* not W_GPU_IDS itself, for 2^30 times */
}

/* ---- memory ---- */

enum { ASKED, HERE, NONE };
static _Atomic uint64_t in_use;
static struct gpu_memory *memories;
static pthread_mutex_t mem_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t mem_cond = PTHREAD_COND_INITIALIZER;

uint64_t gpu_machine_size(void)
{
	struct stat st = { 0 };

	fstat(memory_fd, &st);
	return (uint64_t)st.st_size;
}

uint64_t gpu_memory_used(void)
{
	return in_use;
}

static void unlink_memory(struct gpu_memory *m)
{
	for (struct gpu_memory **p = &memories; *p; p = &(*p)->next)
		if (*p == m) {
			*p = m->next;
			return;
		}
}

struct gpu_memory *gpu_memory_new(uint64_t size, int commands)
{
	struct gpu_memory *m = calloc(1, sizeof(*m));
	uint64_t page = (uint64_t)getpagesize();

	if (!m || !size || size > 1u << 30) {
		free(m);
		return NULL;
	}
	m->id = new_id();
	m->size = (size_t)((size + page - 1) / page * page);
	/* These pages cannot be taken back, so programs get half of the
	 * machine at most: the size that vulkan.c tells them. Without
	 * memory for commands a program would end: an eighth more. */
	if ((in_use += m->size) > gpu_machine_size() / 2 + (commands ? gpu_machine_size() / 8 : 0)) {
		static _Atomic int said;
		in_use -= m->size;
		if (!said++)
			fprintf(stderr, "linoxs: no more memory for the GPU: it can have half of the environment's, %llu MB (linoxs start -m)\n",
				(unsigned long long)(gpu_machine_size() >> 21));
		free(m);
		return NULL;
	}
	pthread_mutex_lock(&mem_lock);
	m->next = memories;
	memories = m;
	pthread_mutex_unlock(&mem_lock);
	frame(W_ALLOC, m->id, 0, &(uint64_t){ m->size }, 8);
	pthread_mutex_lock(&mem_lock);
	while (m->state == ASKED)
		pthread_cond_wait(&mem_cond, &mem_lock);
	pthread_mutex_unlock(&mem_lock);
	if (m->state == NONE) {
		gpu_memory_free(m);
		return NULL;
	}
	return m;
}

void gpu_memory_free(struct gpu_memory *m)
{
	if (!m)
		return;
	pthread_mutex_lock(&mem_lock);
	unlink_memory(m);
	pthread_mutex_unlock(&mem_lock);
	if (m->at)
		munmap(m->at, m->size);
	frame(W_CLOSE, m->id, 0, NULL, 0);
	in_use -= m->size;
	free(m);
}

struct gpu_memory *gpu_memory_at(const void *at)
{
	struct gpu_memory *m;

	pthread_mutex_lock(&mem_lock);
	for (m = memories; m && m->at != at; m = m->next)
		;
	pthread_mutex_unlock(&mem_lock);
	return m;
}

/* W_MEMORY: size, and the number of each page */
static void memory_here(uint32_t id, const uint8_t *p, uint32_t len)
{
	size_t page = (size_t)getpagesize();
	const uint32_t *n = (const uint32_t *)(const void *)(p + 8);
	struct gpu_memory *m;
	uint64_t size;

	if (len < 8)
		return;
	memcpy(&size, p, 8);
	pthread_mutex_lock(&mem_lock);
	for (m = memories; m && m->id != id; m = m->next)
		;
	if (m && m->state == ASKED) {
		size_t pages = m->size / page;
		uint8_t *at = MAP_FAILED;
		int ok = size == m->size && pages == (len - 8) / 4;
		if (ok)
			at = mmap(NULL, m->size, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
		ok = ok && at != MAP_FAILED;
		for (size_t i = 0, k; ok && i < pages; i = k) {
			for (k = i + 1; k < pages && n[k] == n[k - 1] + 1; k++)
				;
			ok = mmap(at + i * page, (k - i) * page, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
				  memory_fd, (off_t)n[i] * (off_t)page) != MAP_FAILED;
		}
		if (at != MAP_FAILED)
			m->at = at;
		m->state = ok ? HERE : NONE;
		pthread_cond_broadcast(&mem_cond);
	}
	pthread_mutex_unlock(&mem_lock);
}

/* ---- clients ---- */

struct sync {
	uint32_t id;
	int refs;
	uint64_t value;
	struct sync *next;
};

struct submit {			/* values for syncs when the GPU has come this far */
	struct client *c;
	uint32_t n;
	struct { struct sync *s; uint64_t value; } at[];
};

struct waiter {			/* the relay's descriptor ID is readable when done */
	uint32_t id, n;
	int any;
	double until;
	struct waiter *next;
	struct { struct sync *s; uint64_t value; } at[];
};

static struct client {
	uint32_t id;
	int ready;		/* has a context in the renderer */
	char name[64];
	uint8_t *in;
	size_t len, room;
	pthread_mutex_t lock;	/* what follows */
	struct sync *syncs;
	struct waiter *waits;
	struct client *next;
} *clients;

static uint32_t next_sync = 1, next_resource = 1;

static double now(void)
{
	return (double)clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1e9;
}

static struct client *client_of(uint32_t id)
{
	for (struct client *c = clients; c; c = c->next)
		if (c->id == id)
			return c;
	return NULL;
}

static struct sync *sync_of(struct client *c, uint32_t id)
{
	for (struct sync *s = c->syncs; s; s = s->next)
		if (s->id == id)
			return s;
	return NULL;
}

static void unref(struct sync *s)
{
	if (!--s->refs)
		free(s);
}

static int wait_done(const struct waiter *w)
{
	uint32_t ok = 0;

	for (uint32_t i = 0; i < w->n; i++)
		ok += w->at[i].s->value >= w->at[i].value;
	return ok == w->n || (w->any && ok);
}

static void free_wait(struct waiter *w)
{
	for (uint32_t i = 0; i < w->n; i++)
		unref(w->at[i].s);
	free(w);
}

/* With the lock: end the waits that are over */
static void look_at_waits(struct client *c)
{
	double t = now();

	for (struct waiter **p = &c->waits, *w; (w = *p);) {
		int done = wait_done(w);
		if (!done && t < w->until) {
			p = &w->next;
			continue;
		}
		*p = w->next;
		frame(done ? W_SIGNAL : W_CLOSE, w->id, 0, NULL, 0);
		free_wait(w);
	}
}

/* From a thread of the renderer's, or from its submit_fence */
static void retire(uint32_t ctx, uint32_t ring, uint64_t fence)
{
	struct submit *s = (struct submit *)(uintptr_t)fence;
	struct client *c = s->c;

	(void)ctx, (void)ring;
	pthread_mutex_lock(&c->lock);
	for (uint32_t i = 0; i < s->n; i++) {
		if (s->at[i].s->value < s->at[i].value)
			s->at[i].s->value = s->at[i].value;
		unref(s->at[i].s);
	}
	look_at_waits(c);
	pthread_mutex_unlock(&c->lock);
	free(s);
}

static void gone(struct client *c, int tell)
{
	if (c->ready)
		vkr_renderer_destroy_context(c->id);	/* retires what is left */
	for (struct client **p = &clients; *p; p = &(*p)->next)
		if (*p == c) {
			*p = c->next;
			break;
		}
	for (struct waiter *w = c->waits, *n; w; w = n) {
		n = w->next;
		frame(W_CLOSE, w->id, 0, NULL, 0);
		free_wait(w);
	}
	for (struct sync *s = c->syncs, *n; s; s = n) {
		n = s->next;
		unref(s);
	}
	if (tell)
		frame(W_GONE, c->id, 0, NULL, 0);
	pthread_mutex_destroy(&c->lock);
	free(c->in);
	free(c);
}

static void answer(struct client *c, uint32_t cmd, const uint32_t *data, uint32_t n)
{
	uint32_t b[64] = { n, cmd };

	if (n)
		memcpy(b + 2, data, n * 4);
	frame(W_DATA, c->id, 0, b, (2 + n) * 4);
}

/* The client reads one byte, and the descriptor with it */
static void give(struct client *c, uint32_t type, uint32_t id)
{
	frame(type, id, c->id, NULL, 0);
	frame(W_DATA, c->id, 0, "", 1);
}

static uint64_t u64(const uint32_t *d)
{
	return d[0] | (uint64_t)d[1] << 32;
}

static int new_blob(struct client *c, const uint32_t *d)
{
	uint64_t size = u64(d + VCMD_RES_CREATE_BLOB_SIZE_LO), id = u64(d + VCMD_RES_CREATE_BLOB_ID_LO);
	struct virgl_resource_vulkan_info info;
	enum virgl_resource_fd_type type;
	uint32_t res = next_resource++, map;
	int fd = -1;

	if (d[VCMD_RES_CREATE_BLOB_TYPE] != VCMD_BLOB_TYPE_HOST3D || !size)
		return -1;
	gpu_exported = NULL;
	if (!vkr_renderer_create_resource(c->id, res, id, size, d[VCMD_RES_CREATE_BLOB_FLAGS], &type, &fd, &map, &info) ||
	    !gpu_exported) {
		if (!id)
			return -1;
		/* The machine has no memory for it (allocate() in vulkan.c).
		 * There is no answer for that, but a descriptor that cannot
		 * be mapped gives the program an error that it may expect. */
		uint32_t none = new_id();
		answer(c, VCMD_RESOURCE_CREATE_BLOB, &res, 1);
		give(c, W_EVENT, none);
		frame(W_CLOSE, none, 0, NULL, 0);
		return 0;
	}
	if (fd >= 0)
		close(fd);
	answer(c, VCMD_RESOURCE_CREATE_BLOB, &res, 1);
	give(c, W_GIVE, gpu_exported->id);
	return 0;
}

static int submit_batches(struct client *c, const uint32_t *d, uint32_t len)
{
	uint32_t n = len ? d[0] : 0;

	if (!len || n > (len - 1) / 6)
		return -1;
	for (uint32_t i = 0; i < n; i++) {
		const struct vcmd_submit_cmd2_batch *b = (const void *)(d + 1 + i * 6);
		uint32_t at = b->sync_offset, ns = b->sync_count;
		struct submit *s = NULL;

		if ((uint64_t)b->cmd_offset + b->cmd_size > len || (uint64_t)at + (uint64_t)ns * 3 > len ||
		    b->ring_idx >= TIMELINES)
			return -1;
		if (b->cmd_size && !vkr_renderer_submit_cmd(c->id, (void *)(d + b->cmd_offset), b->cmd_size * 4))
			return -1;
		if (!ns)
			continue;
		s = calloc(1, sizeof(*s) + ns * sizeof(s->at[0]));
		if (!s)
			return -1;
		s->c = c;
		pthread_mutex_lock(&c->lock);
		for (uint32_t k = 0; k < ns; k++) {
			struct sync *y = sync_of(c, d[at + k * 3]);
			if (!y)
				continue;
			y->refs++;
			s->at[s->n].s = y;
			s->at[s->n++].value = u64(d + at + k * 3 + 1);
		}
		pthread_mutex_unlock(&c->lock);
		if (!(b->flags & VCMD_SUBMIT_CMD2_FLAG_RING_IDX))
			retire(c->id, 0, (uintptr_t)s);
		else if (!vkr_renderer_submit_fence(c->id, VIRGL_RENDERER_FENCE_FLAG_MERGEABLE, b->ring_idx, (uintptr_t)s))
			return -1;	/* S is lost, as the client is now */
	}
	return 0;
}

static int new_wait(struct client *c, const uint32_t *d, uint32_t len)
{
	uint32_t n = len < 2 ? 0 : (len - 2) / 3;
	struct waiter *w = calloc(1, sizeof(*w) + n * sizeof(w->at[0]));

	if (!w || len < 2)
		return -1;
	w->id = new_id();
	w->any = !!(d[VCMD_SYNC_WAIT_FLAGS] & VCMD_SYNC_WAIT_FLAG_ANY);
	w->until = d[VCMD_SYNC_WAIT_TIMEOUT] == UINT32_MAX ? 1e300 : now() + d[VCMD_SYNC_WAIT_TIMEOUT] / 1e3 + 1;
	answer(c, VCMD_SYNC_WAIT, NULL, 0);
	give(c, W_EVENT, w->id);
	pthread_mutex_lock(&c->lock);
	for (uint32_t i = 0; i < n; i++) {
		struct sync *s = sync_of(c, d[2 + i * 3]);
		if (!s)
			continue;
		s->refs++;
		w->at[w->n].s = s;
		w->at[w->n++].value = u64(d + 3 + i * 3);
	}
	w->next = c->waits;
	c->waits = w;
	look_at_waits(c);
	pthread_mutex_unlock(&c->lock);
	return 0;
}

/* One command with its LEN words. -1: the client does not keep to the rules */
static int command(struct client *c, uint32_t cmd, const uint32_t *d, uint32_t len)
{
	static const uint32_t least[] = {
		[VCMD_RESOURCE_UNREF] = 1, [VCMD_RESOURCE_BUSY_WAIT] = 2, [VCMD_PROTOCOL_VERSION] = 1,
		[VCMD_GET_PARAM] = 1, [VCMD_GET_CAPSET] = 2, [VCMD_CONTEXT_INIT] = 1,
		[VCMD_RESOURCE_CREATE_BLOB] = VCMD_RES_CREATE_BLOB_SIZE, [VCMD_SYNC_CREATE] = 2, [VCMD_SYNC_UNREF] = 1,
		[VCMD_SYNC_READ] = 1, [VCMD_SYNC_WRITE] = 3, [VCMD_SYNC_WAIT] = 2, [VCMD_SUBMIT_CMD2] = 1,
	};
	struct sync *s;
	int r = 0;

	if (cmd < sizeof(least) / sizeof(*least) && len < least[cmd])
		return -1;
	switch (cmd) {
	case VCMD_PING_PROTOCOL_VERSION:
		answer(c, cmd, NULL, 0);
		return 0;
	case VCMD_RESOURCE_BUSY_WAIT:
		answer(c, cmd, &(uint32_t){ 0 }, 1);
		return 0;
	case VCMD_PROTOCOL_VERSION:
		answer(c, cmd, &(uint32_t){ d[0] < VTEST_PROTOCOL_VERSION ? d[0] : VTEST_PROTOCOL_VERSION }, 1);
		return 0;
	case VCMD_GET_PARAM: {
		uint32_t a[2] = { d[0] == VCMD_PARAM_MAX_TIMELINE_COUNT, TIMELINES };
		if (!a[0])
			a[1] = 0;
		answer(c, cmd, a, 2);
		return 0;
	}
	case VCMD_GET_CAPSET: {
		uint32_t a[60] = { d[0] == VIRGL_RENDERER_CAPSET_VENUS };
		size_t n = a[0] ? vkr_get_capset(NULL, 0) : 0;
		if (n > sizeof(a) - 4)
			return -1;
		if (n)
			vkr_get_capset(a + 1, 0);
		answer(c, cmd, a, 1 + (uint32_t)n / 4);
		return 0;
	}
	case VCMD_CONTEXT_INIT:
		if (c->ready || d[0] != VIRGL_RENDERER_CAPSET_VENUS ||
		    !vkr_renderer_create_context(c->id, d[0], (uint32_t)strlen(c->name), c->name))
			return -1;
		c->ready = 1;
		return 0;
	}
	if (!c->ready)
		return -1;
	switch (cmd) {
	case VCMD_RESOURCE_CREATE_BLOB:
		return new_blob(c, d);
	case VCMD_RESOURCE_UNREF:
		vkr_renderer_destroy_resource(c->id, d[0]);
		return 0;
	case VCMD_SUBMIT_CMD2:
		return submit_batches(c, d, len);
	case VCMD_SYNC_WAIT:
		return new_wait(c, d, len);
	case VCMD_SYNC_CREATE:
		s = calloc(1, sizeof(*s));
		if (!s)
			return -1;
		*s = (struct sync){ .id = next_sync++, .refs = 1, .value = u64(d) };
		pthread_mutex_lock(&c->lock);
		s->next = c->syncs;
		c->syncs = s;
		pthread_mutex_unlock(&c->lock);
		answer(c, cmd, &s->id, 1);
		return 0;
	case VCMD_SYNC_UNREF:
		pthread_mutex_lock(&c->lock);
		for (struct sync **p = &c->syncs; *p; p = &(*p)->next)
			if ((*p)->id == d[0]) {
				s = *p;
				*p = s->next;
				unref(s);
				break;
			}
		pthread_mutex_unlock(&c->lock);
		return 0;
	case VCMD_SYNC_READ: {
		uint64_t v = 0;
		pthread_mutex_lock(&c->lock);
		if ((s = sync_of(c, d[0])))
			v = s->value;
		pthread_mutex_unlock(&c->lock);
		answer(c, cmd, (const uint32_t *)&v, 2);
		return 0;
	}
	case VCMD_SYNC_WRITE:
		pthread_mutex_lock(&c->lock);
		if ((s = sync_of(c, d[0])))
			s->value = u64(d + 1);
		else
			r = -1;
		look_at_waits(c);
		pthread_mutex_unlock(&c->lock);
		return r;
	}
	fprintf(stderr, "linoxs-gpu: command %u of vtest is not known\n", cmd);
	return -1;
}

static int data(struct client *c, const uint8_t *p, size_t len)
{
	size_t at = 0;

	if (c->len + len > c->room) {
		c->room = (c->len + len) * 2;
		c->in = realloc(c->in, c->room);
		if (!c->in)
			exit(1);
	}
	memcpy(c->in + c->len, p, len);
	c->len += len;
	while (c->len - at >= 8) {
		uint32_t h[2];
		memcpy(h, c->in + at, 8);
		/* this one counts bytes */
		size_t n = h[1] == VCMD_CREATE_RENDERER ? h[0] : (size_t)h[0] * 4;
		if (n > 64 << 20)
			return -1;
		if (c->len - at < 8 + n)
			break;
		if (h[1] == VCMD_CREATE_RENDERER) {
			snprintf(c->name, sizeof(c->name), "%.*s", (int)n, (char *)c->in + at + 8);
		} else {
			uint32_t *d = malloc(n + 8);	/* the renderer wants it aligned */
			if (!d)
				exit(1);
			memcpy(d, c->in + at + 8, n);
			int r = command(c, h[1], d, h[0]);
			free(d);
			if (r)
				return -1;
		}
		at += 8 + n;
	}
	c->len -= at;
	memmove(c->in, c->in + at, c->len);
	return 0;
}

/* ---- */

struct job {
	struct win_frame f;
	struct job *next;
	uint8_t p[] __attribute__((aligned(16)));
};
static struct job *first, **last = &first;
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cond = PTHREAD_COND_INITIALIZER;

/* The clients' commands. They may wait for memory, so someone else reads. */
static void *worker(void *unused)
{
	pthread_setname_np("commands");
	while (1) {
		pthread_mutex_lock(&job_lock);
		while (!first)
			pthread_cond_wait(&job_cond, &job_lock);
		struct job *j = first;
		first = j->next;
		if (!first)
			last = &first;
		pthread_mutex_unlock(&job_lock);

		struct client *c = client_of(j->f.id);
		if (j->f.type == W_GPU && !c) {
			c = calloc(1, sizeof(*c));
			if (!c)
				exit(1);
			c->id = j->f.id;
			pthread_mutex_init(&c->lock, NULL);
			c->next = clients;
			clients = c;
		} else if (c && j->f.type == W_GONE) {
			gone(c, 0);
		} else if (c && j->f.type == W_DATA && data(c, j->p, j->f.len)) {
			fprintf(stderr, "linoxs-gpu: %s: ended, as a command failed\n", c->name);
			gone(c, 1);
		}
		free(j);
	}
	return unused;
}

static int take(void *to, size_t n)
{
	for (size_t at = 0; at < n;) {
		ssize_t r = read(0, (char *)to + at, n - at);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		at += (size_t)r;
	}
	return 0;
}

static void logged(enum virgl_log_level_flags level, const char *message, void *data)
{
	(void)data;
	if (level >= VIRGL_LOG_LEVEL_WARNING || getenv("LINOXS_GPU_LOG"))
		fprintf(stderr, "linoxs-gpu: %s", message);
}

/*
 * Programs in the machine can tell a driver on the Mac a lot. So from here on
 * this process can reach the GPU, the system's own files and Metal's cache of
 * compiled shaders, and nothing else: no file of the user's, no network, no
 * other program. (The C function is old and marked as such, but it is what
 * macOS has for a program that is no app.)
 */
bool _set_user_dir_suffix(const char *);	/* libSystem; in no header */

static const char *box(void)
{
	static const char rules[] =
		"(version 1)(deny default)"
		"(allow file-read-metadata)"
		"(allow file-read* file-map-executable (subpath \"/System\") (subpath \"/usr/lib\") (subpath \"/usr/share\"))"
		"(define cache (subpath \"%s\"))"
		"(allow file-read* file-write* cache)"
		/* for the system's compiler, which puts shaders there */
		"(allow file-issue-extension (require-all cache (extension-class \"com.apple.app-sandbox.read-write\")))"
		"(allow sysctl-read)"
		"(allow process-info* (target self))"
		"(allow iokit-get-properties)"
		"(allow iokit-open (iokit-user-client-class %s))"
		"(allow mach-lookup %s)";
	char cache[PATH_MAX], real[PATH_MAX], *all, *err = NULL;

	if (!confstr(_CS_DARWIN_USER_CACHE_DIR, cache, sizeof(cache)) || !realpath(cache, real))
		return "no cache directory";
	if (strpbrk(real, "\"\\") || !strstr(real, "/linoxs-gpu"))
		return "no cache directory";
	if (asprintf(&all, rules, real,
		     "\"AGXDeviceUserClient\" \"AGXSharedUserClient\" \"IOSurfaceRootUserClient\"",
		     "(xpc-service-name \"com.apple.MTLCompilerService\") (global-name \"com.apple.logd\")") < 0)
		return "no memory";
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	if (sandbox_init(all, 0, &err))
		return err ? err : "it does not start";
#pragma clang diagnostic pop
	free(all);
	return NULL;
}

int main(int argc, char **argv)
{
	static const struct vkr_renderer_callbacks cbs = { logged, retire };
	struct win_frame f;
	const char *why;
	pthread_t t;

	if (argc < 3) {
		fprintf(stderr, "linoxs-gpu is started by linoxs gui\n");
		return 2;
	}
	/* A cache of our own: what others load is not for us to write */
	_set_user_dir_suffix("linoxs-gpu");
	signal(SIGPIPE, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	memory_fd = atoi(argv[1]);
	if ((why = vulkan_load(argv[2])) || !vkr_renderer_init(VKR_RENDERER_THREAD_SYNC | VKR_RENDERER_ASYNC_FENCE_CB, &cbs)) {
		fprintf(stderr, "linoxs-gpu: %s: %s\n", argv[2], why ? why : "the renderer does not start");
		return 1;
	}
	if ((why = box())) {
		fprintf(stderr, "linoxs-gpu: sandbox: %s\n", why);
		return 1;
	}
	pthread_create(&t, NULL, worker, NULL);
	while (!take(&f, sizeof(f)) && f.len <= WIN_MAX) {
		struct job *j = malloc(sizeof(*j) + f.len);
		if (!j || take(j->p, f.len))
			break;
		j->f = f;
		j->next = NULL;
		if (f.type == W_MEMORY) {
			memory_here(f.id, j->p, f.len);
			free(j);
			continue;
		}
		pthread_mutex_lock(&job_lock);
		*last = j;
		last = &j->next;
		pthread_cond_signal(&job_cond);
		pthread_mutex_unlock(&job_lock);
	}
	_exit(0);	/* the machine takes its memory back by itself */
}

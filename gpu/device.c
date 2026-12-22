// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs-gpu --device FD DRIVER: a virtio-gpu device (docs/gpu.md). FD is a
 * socket to the machine's kernel, whose side is Linux's own virtio-gpu driver
 * over arch/um/drivers/virtio_uml.c, so the socket speaks vhost-user.
 *
 * It has no display, only contexts for Venus, Mesa's Vulkan driver. Each is a
 * process of its own (main.c): what a program sends can crash the Mac's
 * driver, and must not end others' drawing. This process never looks at what
 * is drawn. It keeps the queues, gives out the memory that the GPU and
 * programs share (the "window", the end of the machine's memory file), and
 * hands on finished fences.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <mach-o/dyld.h>
#include <limits.h>
#include <unistd.h>

#include "gpu.h"
#include "venus/vkr_renderer.h"
#include "virglrenderer_hw.h"
#include "virtio_gpu.h"

extern char **environ;

static int kernel, calls = -1;		/* the socket; where interrupts go */
static int memory_fd = -1;
static uint8_t *ram;			/* what virtio addresses are in */
static uint64_t ram_size, window_at, window_end;

static void die(const char *why)
{
	fprintf(stderr, "linoxs-gpu: %s\n", why);
	exit(1);
}

static int put(int fd, const void *p, size_t n)
{
	while (n) {
		ssize_t r = write(fd, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		p = (const char *)p + r;
		n -= (size_t)r;
	}
	return 0;
}

static int take(int fd, void *p, size_t n)
{
	while (n) {
		ssize_t r = read(fd, p, n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return -1;
		p = (char *)p + r;
		n -= (size_t)r;
	}
	return 0;
}

/* ---- the window's memory ---- */

struct piece {
	uint64_t at, size;
	int refs;
	struct piece *next;
};
static struct piece *pieces;		/* by address */
static uint64_t in_use, limit;		/* bytes */
static uint64_t used_to;		/* never used from here on: all zeroes */
static pthread_mutex_t mem_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *window;
#define PAGE 16384ull

/*
 * Programs get zeroes, and the Mac gets back what is freed. MADV_ZERO clears
 * shared memory in all its mappings without touching it, and with
 * MADV_FREE_REUSABLE its pages do not count as ours any more.
 */
static uint64_t piece_new(uint64_t size, int commands)
{
	struct piece *n = calloc(1, sizeof(*n)), **p;
	uint64_t at = window_at;

	size = (size + PAGE - 1) / PAGE * PAGE;
	pthread_mutex_lock(&mem_lock);
	/* Without memory for commands a program would end: an eighth more */
	if (!n || !size || size > limit || in_use + size > limit + (commands ? limit / 8 : 0))
		goto none;
	for (p = &pieces; *p && (*p)->at - at < size; p = &(*p)->next)
		at = (*p)->at + (*p)->size;
	if (at + size > window_end)
		goto none;
	*n = (struct piece){ at, size, 1, *p };
	*p = n;
	in_use += size;
	if (at < used_to)
		madvise(window + (at - window_at), size, MADV_FREE_REUSE);
	if (at + size > used_to)
		used_to = at + size;
	pthread_mutex_unlock(&mem_lock);
	return at;
none:
	pthread_mutex_unlock(&mem_lock);
	free(n);
	static _Atomic int said;
	if (!said++)
		fprintf(stderr, "linoxs: no more memory for the GPU: programs can share %llu MB with it\n",
			(unsigned long long)(limit >> 20));
	return NOWHERE;
}

static void piece_ref(uint64_t at)
{
	pthread_mutex_lock(&mem_lock);
	for (struct piece *p = pieces; p; p = p->next)
		if (p->at == at)
			p->refs++;
	pthread_mutex_unlock(&mem_lock);
}

static void piece_unref(uint64_t at)
{
	pthread_mutex_lock(&mem_lock);
	for (struct piece **p = &pieces, *q; (q = *p); p = &q->next)
		if (q->at == at) {
			if (--q->refs)
				break;
			uint8_t *w = window + (at - window_at);
			if (madvise(w, q->size, MADV_ZERO))
				memset(w, 0, q->size);
			madvise(w, q->size, MADV_FREE_REUSABLE);
			in_use -= q->size;
			*p = q->next;
			free(q);
			break;
		}
	pthread_mutex_unlock(&mem_lock);
}

/* ---- queues ---- */

struct desc { uint64_t addr; uint32_t len; uint16_t flags, next; };
struct avail { uint16_t flags, idx, ring[]; };
struct used { uint16_t flags, idx; struct { uint32_t id, len; } ring[]; };
enum { NEXT = 1, WRITE = 2, INDIRECT = 4 };

static struct queue {
	uint32_t num;
	int on;
	struct desc *desc;
	struct avail *avail;
	struct used *used;
	uint16_t seen;
} queues[2];
static pthread_mutex_t used_lock = PTHREAD_MUTEX_INITIALIZER;

struct request {			/* one of the kernel's, until it is answered */
	int queue;
	uint16_t head;
	struct virtio_gpu_ctrl_hdr hdr;
	void *to;			/* where the answer goes: one piece */
	uint32_t room;
	uint64_t number;		/* of its fence, among a context's */
	struct request *next;
};

static void *at(uint64_t addr, uint64_t len)
{
	return addr <= ram_size && len <= ram_size - addr ? ram + addr : NULL;
}

struct vhost {
	uint32_t request, flags, size;
	union {
		uint64_t u64;
		struct { uint32_t index, num; } state;
		struct { uint32_t index, flags; uint64_t desc, used, avail, log; } addr;
		struct { uint32_t num, pad; struct { uint64_t guest, size, user, offset; } r[8]; } mem;
		struct { uint32_t offset, size, flags; uint8_t p[256]; } config;
	} __attribute__((packed));
} __attribute__((packed));

static void answer(struct request *r, const void *p, uint32_t len)
{
	struct queue *q = &queues[r->queue];
	int quiet;

	if (len > r->room)
		len = r->room;
	if (len)
		memcpy(r->to, p, len);
	pthread_mutex_lock(&used_lock);
	uint16_t i = q->used->idx;
	q->used->ring[i % q->num].id = r->head;
	q->used->ring[i % q->num].len = len;
	__atomic_store_n(&q->used->idx, (uint16_t)(i + 1), __ATOMIC_RELEASE);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	quiet = __atomic_load_n(&q->avail->flags, __ATOMIC_RELAXED) & 1;
	if (!quiet && calls >= 0) {
		struct vhost m = { .request = 4 /* VRING_CALL */, .flags = 1, .size = 8, .state = { (uint32_t)r->queue, 0 } };
		put(calls, &m, 20);
	}
	pthread_mutex_unlock(&used_lock);
	free(r);
}

/* An answer without data */
static void done(struct request *r, uint32_t type)
{
	struct virtio_gpu_ctrl_hdr h = { .type = type };

	if (r->hdr.flags & VIRTIO_GPU_FLAG_FENCE) {
		h.flags = r->hdr.flags & (VIRTIO_GPU_FLAG_FENCE | VIRTIO_GPU_FLAG_INFO_RING_IDX);
		h.fence_id = r->hdr.fence_id;
		h.ctx_id = r->hdr.ctx_id;
		h.ring_idx = r->hdr.ring_idx;
	}
	answer(r, &h, sizeof(h));
}

/* ---- contexts ---- */

static struct context {
	int here;
	int fd;				/* its renderer, or -1 */
	int dead;
	pthread_t reader;
	pthread_mutex_t lock;		/* what follows, and writing to fd */
	pthread_cond_t cond;
	struct request *waits;		/* for fences */
	uint64_t last;
	int created;
	struct msg reply;
	uint64_t *held;			/* places that its renderer uses */
	size_t nheld, room;
} contexts[MAX_CONTEXTS];
static uint64_t *usage;			/* by slot: a context's number */
static int usage_fd, spawner;
static const char *the_driver;

static struct context *context(uint32_t id)
{
	return id && id < MAX_CONTEXTS && contexts[id].here ? &contexts[id] : NULL;
}

/* With the lock */
static void hold(struct context *c, uint64_t place)
{
	if (c->nheld == c->room) {
		c->room = c->room ? c->room * 2 : 64;
		c->held = realloc(c->held, c->room * sizeof(*c->held));
		if (!c->held)
			die("no memory");
	}
	c->held[c->nheld++] = place;
}

static int let_go(struct context *c, uint64_t place)
{
	for (size_t i = c->nheld; i--;)
		if (c->held[i] == place) {
			c->held[i] = c->held[--c->nheld];
			return 1;
		}
	return 0;
}

/* With the lock */
static int tell(struct context *c, uint32_t type, uint32_t id, uint64_t a, uint64_t b, uint64_t x, const void *p, size_t len)
{
	struct msg m = { type, id, a, b, x, len };

	return c->fd < 0 || c->dead || put(c->fd, &m, sizeof(m)) || put(c->fd, p, len) ? -1 : 0;
}

static void *reader(void *arg)
{
	struct context *c = arg;
	struct msg m;

	while (!take(c->fd, &m, sizeof(m)) && !m.len) {
		uint64_t place;
		int ok;

		switch (m.type) {
		case R_ALLOC:
			place = piece_new(m.a, m.b == 1);
			pthread_mutex_lock(&c->lock);
			if (place != NOWHERE)
				hold(c, place);
			tell(c, R_PLACE, 0, place, 0, 0, NULL, 0);
			pthread_mutex_unlock(&c->lock);
			break;
		case R_FREE:
			pthread_mutex_lock(&c->lock);
			ok = let_go(c, m.a);
			pthread_mutex_unlock(&c->lock);
			if (ok)
				piece_unref(m.a);
			break;
		case R_CREATED:
			pthread_mutex_lock(&c->lock);
			c->reply = m;
			c->created = 1;
			/* a reference for the resource, while the renderer has its own */
			ok = 0;
			for (size_t i = 0; i < c->nheld && !ok; i++)
				ok = c->held[i] == m.a;
			if (ok)
				piece_ref(m.a);
			else
				c->reply.a = NOWHERE;
			pthread_cond_broadcast(&c->cond);
			pthread_mutex_unlock(&c->lock);
			break;
		case R_RETIRE:
			pthread_mutex_lock(&c->lock);
			for (struct request **p = &c->waits, *r; (r = *p); p = &r->next)
				if (r->number == m.a) {
					*p = r->next;
					done(r, VIRTIO_GPU_RESP_OK_NODATA);
					break;
				}
			pthread_mutex_unlock(&c->lock);
			break;
		}
	}
	/* It has ended. Nobody is to wait for what it will not do. */
	pthread_mutex_lock(&c->lock);
	c->dead = 1;
	for (struct request *r = c->waits, *n; r; r = n) {
		n = r->next;
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
	}
	c->waits = NULL;
	usage[c - contexts] = 0;
	pthread_cond_broadcast(&c->cond);
	size_t n = c->nheld;
	uint64_t *h = c->held;
	c->held = NULL;
	c->nheld = c->room = 0;
	pthread_mutex_unlock(&c->lock);
	while (n--)
		piece_unref(h[n]);
	free(h);
	return NULL;
}

/* A process that starts renderers for us, as we are in a sandbox and they are
 * to be in another. For each byte that comes in, a descriptor goes out. */
static void spawn_loop(int s, const char *driver)
{
	char self[PATH_MAX];
	uint32_t n = sizeof(self);
	char ask;

	signal(SIGCHLD, SIG_IGN);	/* no zombies */
	if (_NSGetExecutablePath(self, &n))
		_exit(1);
	while (!take(s, &ask, 1)) {
		int p[2], fd = -1;
		char lim[32];
		pid_t pid;
		posix_spawn_file_actions_t f;
		posix_spawnattr_t a;

		snprintf(lim, sizeof(lim), "%llu", (unsigned long long)limit);
		char *argv[] = { self, "--renderer", (char *)driver, lim, NULL };
		if (!socketpair(AF_UNIX, SOCK_STREAM, 0, p)) {
			for (int i = 0; i < 2; i++) {
				setsockopt(p[i], SOL_SOCKET, SO_SNDBUF, &(int){ 1 << 20 }, sizeof(int));
				setsockopt(p[i], SOL_SOCKET, SO_RCVBUF, &(int){ 1 << 20 }, sizeof(int));
			}
			posix_spawn_file_actions_init(&f);
			posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
			posix_spawn_file_actions_adddup2(&f, 2, 1);
			posix_spawn_file_actions_addinherit_np(&f, 2);
			/* over 3, 4, 5, which may be the sources: by way of higher ones */
			posix_spawn_file_actions_adddup2(&f, p[1], 13);
			posix_spawn_file_actions_adddup2(&f, memory_fd, 14);
			posix_spawn_file_actions_adddup2(&f, usage_fd, 15);
			posix_spawn_file_actions_adddup2(&f, 13, FD_DEVICE);
			posix_spawn_file_actions_adddup2(&f, 14, FD_MEMORY);
			posix_spawn_file_actions_adddup2(&f, 15, FD_USAGE);
			for (int i = 13; i < 16; i++)
				posix_spawn_file_actions_addclose(&f, i);
			posix_spawnattr_init(&a);
			posix_spawnattr_setflags(&a, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGDEF);
			sigset_t all;
			sigfillset(&all);
			posix_spawnattr_setsigdefault(&a, &all);
			fd = p[0];
			if (posix_spawn(&pid, self, &f, &a, argv, environ)) {
				close(fd);
				fd = -1;
			}
			posix_spawn_file_actions_destroy(&f);
			posix_spawnattr_destroy(&a);
			close(p[1]);
		}
		union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int))]; } c = { 0 };
		char ok = fd >= 0;
		struct iovec v = { &ok, 1 };
		struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
		if (ok) {
			m.msg_control = &c;
			m.msg_controllen = sizeof(c);
			c.h.cmsg_len = CMSG_LEN(sizeof(int));
			c.h.cmsg_level = SOL_SOCKET;
			c.h.cmsg_type = SCM_RIGHTS;
			memcpy(CMSG_DATA(&c.h), &fd, sizeof(fd));
		}
		sendmsg(s, &m, 0);
		/* Ours stays open until the other side has it: macOS can take
		 * a socket that is only on its way for one that nobody has,
		 * and close it, when others are closed at that moment */
		if (fd >= 0) {
			take(s, &ok, 1);
			close(fd);
		}
	}
	_exit(0);
}

/* N bytes and, if there is one, a descriptor */
static int take_fd(int s, void *p, size_t n, int *fd)
{
	union { struct cmsghdr h; char b[CMSG_SPACE(sizeof(int) * 2)]; } c = { 0 };
	struct iovec v = { p, n };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = &c, .msg_controllen = sizeof(c) };
	ssize_t r;

	*fd = -1;
	do
		r = recvmsg(s, &m, 0);
	while (r < 0 && errno == EINTR);
	if (r <= 0)
		return -1;
	for (struct cmsghdr *h = m.msg_controllen >= sizeof(*h) ? CMSG_FIRSTHDR(&m) : NULL; h; h = CMSG_NXTHDR(&m, h))
		if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS && h->cmsg_len >= CMSG_LEN(sizeof(*fd)))
			memcpy(fd, CMSG_DATA(h), sizeof(*fd));
	return take(s, (char *)p + r, n - (size_t)r);
}

/*
 * A new renderer's socket, or -1. It takes a tenth of a second until one can
 * draw, most of it Metal's, so there is always one that nobody has asked for
 * yet: this fetches that, and asks for the next.
 */
static int renderer_new(void)
{
	for (int tries = 0; tries < 3; tries++) {
		char ok = 0, c;
		int fd = -1;

		if (take_fd(spawner, &ok, 1, &fd))
			die("cannot start renderers");
		if (fd >= 0)
			put(spawner, &ok, 1);		/* it has arrived */
		put(spawner, &ok, 1);
		if (fd < 0)
			continue;
		if (recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT))
			return fd;
		close(fd);				/* it died as it waited */
	}
	return -1;
}

static int context_new(uint32_t id, uint32_t init, const char *name, size_t len)
{
	struct context *c;

	if (!id || id >= MAX_CONTEXTS || contexts[id].here)
		return -1;
	c = &contexts[id];
	memset(c, 0, sizeof(*c));
	c->fd = -1;
	pthread_mutex_init(&c->lock, NULL);
	pthread_cond_init(&c->cond, NULL);
	c->here = 1;
	/* Others are a program's that only allocates or looks: no renderer */
	if ((init & VIRTIO_GPU_CONTEXT_INIT_CAPSET_ID_MASK) != VIRGL_RENDERER_CAPSET_VENUS)
		return 0;
	usage[id] = 0;
	c->fd = renderer_new();
	if (c->fd < 0) {
		c->here = 0;
		return -1;
	}
	pthread_create(&c->reader, NULL, reader, c);
	pthread_mutex_lock(&c->lock);
	tell(c, R_START, id, 0, 0, 0, name, len);
	pthread_mutex_unlock(&c->lock);
	return 0;
}

static void context_end(struct context *c)
{
	if (c->fd >= 0) {
		shutdown(c->fd, SHUT_RDWR);	/* it ends, and so does the reader */
		pthread_join(c->reader, NULL);
		close(c->fd);
	}
	pthread_mutex_destroy(&c->lock);
	pthread_cond_destroy(&c->cond);
	c->here = 0;
}

/* ---- resources: memory with a number ---- */

struct resource {
	uint32_t id, map_info;
	uint64_t place, size;
	int plain;			/* made without a VkDeviceMemory */
	uint32_t *in;			/* contexts that know it */
	size_t n;
	struct resource *next;
};
static struct resource *resources[1024];

static struct resource **find(uint32_t id)
{
	struct resource **p = &resources[id % 1024];

	while (*p && (*p)->id != id)
		p = &(*p)->next;
	return p;
}

static void known_in(struct resource *r, uint32_t ctx)
{
	r->in = realloc(r->in, (r->n + 1) * sizeof(*r->in));
	if (!r->in)
		die("no memory");
	r->in[r->n++] = ctx;
}

static uint32_t create_blob(const struct virtio_gpu_resource_create_blob *b)
{
	struct context *c = context(b->hdr.ctx_id);
	uint32_t flags = b->blob_flags;
	struct msg m;

	if (b->blob_mem != VIRTIO_GPU_BLOB_MEM_HOST3D || !c || !b->size || !b->resource_id || *find(b->resource_id))
		return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
	/* The renderer keeps what is needed for an import only with this flag */
	if (flags & VIRTIO_GPU_BLOB_FLAG_USE_SHAREABLE)
		flags |= VIRTIO_GPU_BLOB_FLAG_USE_CROSS_DEVICE;
	pthread_mutex_lock(&c->lock);
	c->created = 0;
	tell(c, R_CREATE, b->resource_id, b->blob_id, b->size, flags, NULL, 0);
	while (!c->created && !c->dead && c->fd >= 0)
		pthread_cond_wait(&c->cond, &c->lock);
	m = c->reply;
	int ok = c->created && m.a != NOWHERE;
	pthread_mutex_unlock(&c->lock);
	if (!ok)
		return VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY;
	struct resource *r = calloc(1, sizeof(*r));
	if (!r)
		die("no memory");
	*r = (struct resource){ b->resource_id, (uint32_t)m.b, m.a, b->size, !b->blob_id, NULL, 0, NULL };
	known_in(r, b->hdr.ctx_id);
	*find(r->id) = r;
	return VIRTIO_GPU_RESP_OK_NODATA;
}

static void attach(uint32_t ctx, uint32_t id)
{
	struct context *c = context(ctx);
	struct resource *r = *find(id);

	if (!c || !r)
		return;
	for (size_t i = 0; i < r->n; i++)
		if (r->in[i] == ctx)
			return;
	known_in(r, ctx);
	pthread_mutex_lock(&c->lock);
	if (c->fd >= 0 && !c->dead) {
		piece_ref(r->place);
		hold(c, r->place);
		tell(c, R_IMPORT, id, r->place, r->size, (uint64_t)r->plain, NULL, 0);
	}
	pthread_mutex_unlock(&c->lock);
}

static void detach(uint32_t ctx, uint32_t id)
{
	struct context *c = context(ctx);
	struct resource *r = *find(id);

	for (size_t i = 0; r && i < r->n; i++)
		if (r->in[i] == ctx) {
			r->in[i] = r->in[--r->n];
			if (!c)
				return;
			pthread_mutex_lock(&c->lock);
			tell(c, R_UNREF, id, 0, 0, 0, NULL, 0);
			pthread_mutex_unlock(&c->lock);
			return;
		}
}

static void unref(uint32_t id)
{
	struct resource **p = find(id), *r = *p;

	if (!r)
		return;
	while (r->n)
		detach(r->in[0], id);
	*p = r->next;
	piece_unref(r->place);
	free(r->in);
	free(r);
}

/* ---- commands ---- */

static void command(struct request *r, const uint8_t *p, uint32_t len)
{
#define AS(type) const struct type *q = (const void *)p; if (len < sizeof(*q)) break
	struct context *c;

	switch (r->hdr.type) {
	case VIRTIO_GPU_CMD_GET_CAPSET_INFO: {
		AS(virtio_gpu_get_capset_info);
		struct virtio_gpu_resp_capset_info a = { .hdr.type = VIRTIO_GPU_RESP_OK_CAPSET_INFO };
		if (q->capset_index)
			break;
		a.capset_id = VIRGL_RENDERER_CAPSET_VENUS;
		a.capset_max_size = (uint32_t)vkr_get_capset(NULL, 0);
		answer(r, &a, sizeof(a));
		return;
	}
	case VIRTIO_GPU_CMD_GET_CAPSET: {
		AS(virtio_gpu_get_capset);
		struct { struct virtio_gpu_ctrl_hdr h; uint8_t b[1024]; } a = { .h.type = VIRTIO_GPU_RESP_OK_CAPSET };
		if (q->capset_id != VIRGL_RENDERER_CAPSET_VENUS || vkr_get_capset(NULL, 0) > sizeof(a.b))
			break;
		answer(r, &a, (uint32_t)(sizeof(a.h) + vkr_get_capset(a.b, 0)));
		return;
	}
	case VIRTIO_GPU_CMD_CTX_CREATE: {
		AS(virtio_gpu_ctx_create);
		size_t n = q->nlen < sizeof(q->debug_name) ? q->nlen : sizeof(q->debug_name);
		if (context_new(r->hdr.ctx_id, q->context_init, q->debug_name, strnlen(q->debug_name, n)))
			break;
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
		return;
	}
	case VIRTIO_GPU_CMD_CTX_DESTROY:
		if ((c = context(r->hdr.ctx_id)))
			context_end(c);
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
		return;
	case VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE: {
		AS(virtio_gpu_ctx_resource);
		attach(r->hdr.ctx_id, q->resource_id);
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
		return;
	}
	case VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE: {
		AS(virtio_gpu_ctx_resource);
		detach(r->hdr.ctx_id, q->resource_id);
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
		return;
	}
	case VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB: {
		AS(virtio_gpu_resource_create_blob);
		done(r, create_blob(q));
		return;
	}
	case VIRTIO_GPU_CMD_RESOURCE_UNREF: {
		AS(virtio_gpu_resource_unref);
		unref(q->resource_id);
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
		return;
	}
	case VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB: {
		AS(virtio_gpu_resource_map_blob);
		struct resource *s = *find(q->resource_id);
		if (!s)
			break;
		/* We say where it is (VIRTIO_GPU_F_LINOXS_PLACES) */
		struct virtio_gpu_resp_map_info a = { .hdr.type = VIRTIO_GPU_RESP_OK_MAP_INFO, .map_info = s->map_info,
			.padding = (uint32_t)((s->place - window_at) / PAGE) };
		answer(r, &a, sizeof(a));
		return;
	}
	case VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB:
		done(r, VIRTIO_GPU_RESP_OK_NODATA);
		return;
	case VIRTIO_GPU_CMD_SUBMIT_3D: {
		AS(virtio_gpu_cmd_submit);
		uint32_t size = q->size;
		c = context(r->hdr.ctx_id);
		if (!c || c->fd < 0 || size > len - sizeof(*q))
			break;
		pthread_mutex_lock(&c->lock);
		int bad = size && tell(c, R_SUBMIT, 0, 0, 0, 0, q + 1, size);
		if (!bad && !c->dead && r->hdr.flags & VIRTIO_GPU_FLAG_FENCE) {
			uint32_t ring = r->hdr.flags & VIRTIO_GPU_FLAG_INFO_RING_IDX ? r->hdr.ring_idx : 0;
			r->number = ++c->last;
			r->next = c->waits;
			c->waits = r;
			/* if this fails the reader answers */
			tell(c, R_FENCE, ring, r->number, 0, 0, NULL, 0);
			pthread_mutex_unlock(&c->lock);
			return;
		}
		bad |= c->dead;
		pthread_mutex_unlock(&c->lock);
		done(r, bad ? VIRTIO_GPU_RESP_ERR_UNSPEC : VIRTIO_GPU_RESP_OK_NODATA);
		return;
	}
	}
	done(r, VIRTIO_GPU_RESP_ERR_UNSPEC);
#undef AS
}

static void kicked(uint32_t n)
{
	struct queue *q = &queues[n];
	static uint8_t *b;
	static size_t room;

	while (q->on && q->seen != __atomic_load_n(&q->avail->idx, __ATOMIC_ACQUIRE)) {
		struct request *r = calloc(1, sizeof(*r));
		uint16_t head = q->avail->ring[q->seen++ % q->num];
		struct desc *t = q->desc;
		uint32_t count = q->num, i = head;
		size_t len = 0;

		if (!r)
			die("no memory");
		r->queue = (int)n;
		r->head = head;
		for (uint32_t steps = 0; i < count && steps < 65536; steps++) {
			struct desc d = t[i];
			if (d.flags & INDIRECT) {
				t = at(d.addr, d.len);
				count = d.len / sizeof(*t);
				i = 0;
				if (!t)
					break;
				continue;
			}
			void *p = at(d.addr, d.len);
			if (!p)
				break;
			if (d.flags & WRITE) {
				if (!r->to) {
					r->to = p;
					r->room = d.len;
				}
			} else if (len + d.len <= 256u << 20) {
				if (len + d.len > room) {
					room = (len + d.len) * 2;
					b = realloc(b, room);
					if (!b)
						die("no memory");
				}
				memcpy(b + len, p, d.len);
				len += d.len;
			}
			if (!(d.flags & NEXT))
				break;
			i = d.next;
		}
		if (n || len < sizeof(r->hdr)) {	/* the cursor's queue: no display */
			answer(r, NULL, 0);
			continue;
		}
		memcpy(&r->hdr, b, sizeof(r->hdr));
		command(r, b, (uint32_t)len);
	}
}

/* ---- the kernel's side ---- */

static void reply(struct vhost *m, uint32_t size)
{
	m->flags = 1 | 4;	/* version, a reply */
	m->size = size;
	if (put(kernel, m, 12 + size))
		exit(0);
}

static void memory(const struct vhost *m, int fd)
{
	struct stat st;
	uint64_t all = 0;
	size_t n = sizeof(all);

	/* one piece: addresses are offsets in the file */
	if (memory_fd >= 0 || fd < 0 || m->mem.num != 1 || fstat(fd, &st))
		die("the machine's memory is not as expected");
	memory_fd = fd;
	ram_size = m->mem.r[0].guest + m->mem.r[0].size;
	window_at = ram_size;
	window_end = (uint64_t)st.st_size;
	used_to = window_at;
	sysctlbyname("hw.memsize", &all, &n, NULL, 0);
	/* A quarter of the Mac's memory, in a window that is larger so that
	 * there is always a piece in one */
	limit = all / 4 < (window_end - window_at) / 2 ? all / 4 : (window_end - window_at) / 2;
	ram = mmap(NULL, ram_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	window = mmap(NULL, window_end - window_at, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)window_at);
	if (ram == MAP_FAILED || window == MAP_FAILED)
		die("cannot map the machine's memory");

	/* Now the spawner has what it needs. Nothing but this thread runs yet. */
	int s[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, s))
		die("no socket");
	pid_t pid = fork();
	if (!pid) {
		close(s[0]);
		close(kernel);
		if (calls >= 0)
			close(calls);
		spawn_loop(s[1], the_driver);
	}
	close(s[1]);
	spawner = s[0];
	put(spawner, "", 1);		/* the first, for renderer_new */
	const char *why = pid < 0 ? "no process" : sandbox(0);
	if (why)
		die(why);
}

int device_main(int fd, const char *driver)
{
	static struct vhost m;
	char name[] = "/tmp/linoxs-gpu.XXXXXX";

	signal(SIGPIPE, SIG_IGN);	/* a renderer may end as we write to it */
	kernel = fd;
	the_driver = driver;
	usage_fd = mkstemp(name);
	unlink(name);
	ftruncate(usage_fd, MAX_CONTEXTS * 8);
	usage = mmap(NULL, MAX_CONTEXTS * 8, PROT_READ | PROT_WRITE, MAP_SHARED, usage_fd, 0);
	if (usage == MAP_FAILED)
		die("no memory");

	while (1) {
		int got;
		if (take_fd(kernel, &m, 12, &got))
			break;
		if (m.size > sizeof(m) - 12 || take(kernel, &m.u64, m.size))
			break;
		switch (m.request) {
		case 1:		/* GET_FEATURES */
			m.u64 = 1ull << VIRTIO_GPU_F_VIRGL | 1ull << VIRTIO_GPU_F_RESOURCE_BLOB |
				1ull << VIRTIO_GPU_F_CONTEXT_INIT | 1ull << VIRTIO_GPU_F_LINOXS_PLACES |
				1ull << 28 /* indirect */ | 1ull << 30 /* protocol */ | 1ull << 32 /* version 1 */;
			reply(&m, 8);
			break;
		case 15:	/* GET_PROTOCOL_FEATURES: our requests, configuration, kicks and calls as messages */
			m.u64 = 1 << 5 | 1 << 9 | 1 << 14;
			reply(&m, 8);
			break;
		case 5:		/* SET_MEM_TABLE */
			memory(&m, got);
			got = -1;
			break;
		case 8:		/* SET_VRING_NUM */
			if (m.state.index < 2)
				queues[m.state.index].num = m.state.num;
			break;
		case 9: {	/* SET_VRING_ADDR */
			if (m.addr.index > 1)
				break;
			struct queue *q = &queues[m.addr.index];
			q->desc = at(m.addr.desc, 16ull * q->num);
			q->avail = at(m.addr.avail, 6 + 2ull * q->num);
			q->used = at(m.addr.used, 6 + 8ull * q->num);
			break;
		}
		case 10:	/* SET_VRING_BASE */
			if (m.state.index < 2)
				queues[m.state.index].seen = (uint16_t)m.state.num;
			break;
		case 18:	/* SET_VRING_ENABLE */
			if (m.state.index < 2) {
				struct queue *q = &queues[m.state.index];
				q->on = m.state.num && q->num && q->desc && q->avail && q->used;
			}
			break;
		case 21:	/* SET_SLAVE_REQ_FD */
			calls = got;
			got = -1;
			break;
		case 24: {	/* GET_CONFIG */
			struct virtio_gpu_config g = { .num_capsets = 1 };
			uint32_t n = m.config.size;
			if (n > sizeof(m.config.p))
				break;
			memset(m.config.p, 0, n);
			memcpy(m.config.p, &g, n < sizeof(g) ? n : sizeof(g));
			reply(&m, 12 + n);
			break;
		}
		case 35:	/* VRING_KICK */
			if (m.state.index < 2)
				kicked(m.state.index);
			break;
		}
		if (got >= 0)
			close(got);
	}
	exit(0);	/* the machine has gone; renderers see that we have */
}

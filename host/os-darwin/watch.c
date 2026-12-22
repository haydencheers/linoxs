// SPDX-License-Identifier: GPL-2.0
/*
 * Changes to files on the Mac, for programs in the guest that watch a shared
 * folder (kernel fs/hostfs/hostfs_watch.c).
 *
 * FSEvents reports them, for a whole tree at once; not those that this
 * process makes, which Linux knows about. Each goes to the kernel as one
 * datagram. The framework is loaded when the first folder is watched, as it
 * would make every start slower.
 */
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "internal.h"
#include <linoxs/hostabi.h>

#define FUNCTIONS(X) \
	X(FSEventStreamCreate) X(FSEventStreamSetDispatchQueue) \
	X(FSEventStreamStart) X(FSEventStreamStop) X(FSEventStreamInvalidate) \
	X(FSEventStreamRelease) X(CFStringCreateWithCString) X(CFStringGetCString) \
	X(CFArrayCreate) X(CFArrayGetValueAtIndex) X(CFDictionaryGetValue) \
	X(CFNumberGetValue) X(CFRelease)
#define POINTER(f) static __typeof__(&f) p_##f;
FUNCTIONS(POINTER)
static const CFArrayCallBacks *p_array_callbacks;
/* Not CFSTR(): that needs the framework at link time. */
static CFStringRef key_path, key_ino;

static int loaded;
static int sv[2] = { -1, -1 };
static dispatch_queue_t queue;

#define MAX_WATCHES 64
static struct watch {
	unsigned int id;
	FSEventStreamRef stream;
	char *root;
	size_t root_len;
	struct timespec since;
	struct timespec last;		/* when events last came */
} watches[MAX_WATCHES];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int load(void)
{
	void *h;

	if (loaded)
		return loaded > 0;
	loaded = -1;
	h = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY);
	if (!h)
		return 0;
#define LOOKUP(f) if (!(p_##f = (__typeof__(&f))dlsym(h, #f))) return 0;
	FUNCTIONS(LOOKUP)
	p_array_callbacks = dlsym(h, "kCFTypeArrayCallBacks");
	if (!p_array_callbacks)
		return 0;
	key_path = p_CFStringCreateWithCString(NULL, "path", kCFStringEncodingUTF8);
	key_ino = p_CFStringCreateWithCString(NULL, "fileID", kCFStringEncodingUTF8);
	queue = dispatch_queue_create("linoxs.watch", DISPATCH_QUEUE_SERIAL);
	return (loaded = 1);
}

/*
 * FSEvents repeats what it said of a file before with each later change:
 * "created, renamed, modified" for a chmod. So remember the files that we
 * reported, under their inode and path, and look at what is different now.
 * On the queue only. A file that others push out of the table can be reported
 * as new a second time; with four places for each hash that takes many files.
 */
#define PLACES 4
static struct seen {
	unsigned long long key;
	long long mtime, ctime, size;
	int told;			/* that it is new here */
} seen[1 << 14][PLACES];

static unsigned int what_is_new(unsigned int what, const char *path, unsigned long long ino,
				const struct timespec *since, int again)
{
	unsigned long long key = ino * 0x9e3779b97f4a7c15ull;
	struct stat st;
	struct seen *s, now;

	for (const char *p = path; *p; p++)
		key = (key ^ (unsigned char)*p) * 0x100000001b3ull;
	struct seen *set = seen[key >> 50];
	s = set;
	while (s < set + PLACES && s->key != key)
		s++;
	int known = s < set + PLACES;
	if (lstat(path, &st) || st.st_ino != ino) {
		if (known)
			s->key = 0;
		return what;		/* gone */
	}
	now = (struct seen){ .key = key, .size = st.st_size,
		.mtime = st.st_mtimespec.tv_sec * 1000000000ll + st.st_mtimespec.tv_nsec,
		.ctime = st.st_ctimespec.tv_sec * 1000000000ll + st.st_ctimespec.tv_nsec };
	what &= ~(unsigned int)LINOXS_FILE_REMOVED;
	if (known) {
		/* AGAIN: it was made lately, and the event that says so may be
		 * one of the lost ones, though a later one came. */
		if (!again || s->told)
			what &= ~(unsigned int)(LINOXS_FILE_CREATED | LINOXS_FILE_MOVED);
		if (s->mtime == now.mtime && s->size == now.size)
			what &= ~(unsigned int)LINOXS_FILE_MODIFIED;
		if (s->ctime == now.ctime)
			what &= ~(unsigned int)LINOXS_FILE_ATTRIB;
	} else {
		s = set;			/* the oldest one goes */
		memmove(set + 1, set, (PLACES - 1) * sizeof(*set));
		*s = (struct seen){ .key = key, .size = -1 };
		if (st.st_birthtimespec.tv_sec < since->tv_sec ||
		    (st.st_birthtimespec.tv_sec == since->tv_sec &&
		     st.st_birthtimespec.tv_nsec < since->tv_nsec))
			what &= ~(unsigned int)LINOXS_FILE_CREATED;
	}
	if (what & (LINOXS_FILE_CREATED | LINOXS_FILE_MOVED))
		s->told = 1;
	/* Remember only what we pass on: the file can be newer already than
	 * this event, and the event that says so is still to come. */
	if (what & LINOXS_FILE_MODIFIED) {
		s->mtime = now.mtime;
		s->size = now.size;
	}
	if (what & LINOXS_FILE_ATTRIB)
		s->ctime = now.ctime;
	return what;
}

/* To the kernel: PATH is WHAT. Changes m. */
struct message {
	struct linoxs_file_event e;
	char path[PATH_MAX];
};

static void tell(struct watch *w, struct message *m)
{
	size_t len = strlen(m->path);

	if (len <= w->root_len + 1 && !(m->e.what & LINOXS_FILE_MISSED))
		return;			/* the folder itself */
	char *rel = m->path + (len > w->root_len ? w->root_len + 1 : len);
	memmove(m->path, rel, strlen(rel) + 1);
	/* macOS says that the other end is full with ENOBUFS. Wait:
	 * FSEvents keeps the rest meanwhile. */
	while (send(sv[1], m, sizeof(m->e) + strlen(m->path) + 1, 0) < 0 &&
	       (errno == ENOBUFS || errno == EAGAIN || errno == EINTR))
		usleep(1000);
}

static int before(const struct timespec *a, const struct timespec *b)
{
	return a->tv_sec != b->tv_sec ? a->tv_sec < b->tv_sec : a->tv_nsec < b->tv_nsec;
}

/*
 * FSEvents has lost changes in and below DIR, as it does when the Mac is busy
 * and many files change. Look for those since KNOWN, when all was well. What
 * is gone cannot be found so. Changes that the guest has made itself since
 * then are reported as well.
 */
static void look_again(struct watch *w, char *dir, const struct timespec *known)
{
	static struct message m;	/* on the queue only */
	char *dirs[] = { dir, NULL };
	FTS *t = fts_open(dirs, FTS_PHYSICAL | FTS_NOCHDIR | FTS_XDEV, NULL);
	FTSENT *f;

	while (t && (f = fts_read(t))) {
		const struct stat *st = f->fts_statp;
		unsigned int what = 0;

		if (f->fts_info == FTS_DP || f->fts_info == FTS_NS || f->fts_info == FTS_DNR ||
		    f->fts_info == FTS_ERR || before(&st->st_ctimespec, known) ||
		    f->fts_pathlen >= sizeof(m.path))
			continue;
		if (!before(&st->st_birthtimespec, known))
			what |= LINOXS_FILE_CREATED;
		if (f->fts_info != FTS_D) {
			what |= LINOXS_FILE_ATTRIB;
			if (!before(&st->st_mtimespec, known))
				what |= LINOXS_FILE_MODIFIED;
		}
		if (what)
			what = what_is_new(what, f->fts_path, st->st_ino, &w->since, 1);
		if (!what)
			continue;
		m.e = (struct linoxs_file_event){ .id = w->id,
			.what = what | (f->fts_info == FTS_D ? LINOXS_FILE_IS_DIR : 0) };
		strcpy(m.path, f->fts_path);
		tell(w, &m);
	}
	if (t)
		fts_close(t);
}

static void on_events(ConstFSEventStreamRef stream, void *info, size_t n, void *paths,
		      const FSEventStreamEventFlags *flags, const FSEventStreamEventId *ids)
{
	struct watch *w = info;
	static struct message m;	/* on the queue only */
	struct timespec known = w->last;

	(void)stream; (void)ids;
	clock_gettime(CLOCK_REALTIME, &w->last);
	/* Events may have been on their way for a while when those came. */
	known.tv_sec -= 10;
	if (before(&known, &w->since))
		known = w->since;
	/* For the test: lose all of every Nth batch, as macOS does now and then */
	static int lose = -1, batch;
	if (lose < 0)
		lose = getenv("LINOXS_WATCH_LOSE") ? atoi(getenv("LINOXS_WATCH_LOSE")) : 0;
	if (lose > 0 && ++batch % lose == 0) {
		m.e = (struct linoxs_file_event){ .id = w->id, .what = LINOXS_FILE_MISSED };
		strcpy(m.path, w->root);
		look_again(w, m.path, &known);
		tell(w, &m);
		return;
	}

	for (size_t i = 0; i < n; i++) {
		CFDictionaryRef d = p_CFArrayGetValueAtIndex(paths, (CFIndex)i);
		CFStringRef path = p_CFDictionaryGetValue(d, key_path);
		CFNumberRef ino = p_CFDictionaryGetValue(d, key_ino);
		FSEventStreamEventFlags f = flags[i];
		long long v = 0;

		m.e = (struct linoxs_file_event){ .id = w->id };
		if (ino)
			p_CFNumberGetValue(ino, kCFNumberSInt64Type, &v);
		if (f & kFSEventStreamEventFlagMustScanSubDirs)
			m.e.what |= LINOXS_FILE_MISSED;
		if (f & kFSEventStreamEventFlagItemRenamed)
			m.e.what |= LINOXS_FILE_MOVED;
		if (f & kFSEventStreamEventFlagItemCreated)
			m.e.what |= LINOXS_FILE_CREATED;
		if (f & kFSEventStreamEventFlagItemRemoved)
			m.e.what |= LINOXS_FILE_REMOVED;
		if (f & kFSEventStreamEventFlagItemModified)
			m.e.what |= LINOXS_FILE_MODIFIED;
		if (f & (kFSEventStreamEventFlagItemInodeMetaMod | kFSEventStreamEventFlagItemChangeOwner |
			 kFSEventStreamEventFlagItemXattrMod))
			m.e.what |= LINOXS_FILE_ATTRIB;
		if (f & kFSEventStreamEventFlagItemIsDir)
			m.e.what |= LINOXS_FILE_IS_DIR;
		if (!path || !p_CFStringGetCString(path, m.path, sizeof(m.path), kCFStringEncodingUTF8))
			continue;
		if (!(m.e.what & LINOXS_FILE_MISSED))
			m.e.what = what_is_new(m.e.what, m.path, (unsigned long long)v, &w->since, 0);
		if (!(m.e.what & ~(unsigned int)LINOXS_FILE_IS_DIR))
			continue;
		if (m.e.what & LINOXS_FILE_MISSED)
			look_again(w, m.path, &known);
		tell(w, &m);
	}
}

int os_watch_fd(void)
{
	int big = 1 << 20;

	if (sv[0] >= 0)
		return sv[0];
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv))
		return NEG_ERRNO();
	for (int i = 0; i < 2; i++) {
		fcntl(sv[i], F_SETFD, FD_CLOEXEC);
		setsockopt(sv[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof(big));
		setsockopt(sv[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof(big));
	}
	fcntl(sv[0], F_SETFL, O_NONBLOCK);
	return sv[0];
}

int os_watch_start(const char *path, unsigned int id)
{
	char real[PATH_MAX];
	struct watch *w = NULL;
	int err = -linoxs_errno(ENOSPC);

	if (os_watch_fd() < 0 || !realpath(path, real))
		return NEG_ERRNO();
	/* Only what the machine may reach, where it really is (grant.c) */
	char allowed[PATH_MAX];
	err = hostfs_allow(real, 2, allowed, NULL);
	if (err)
		return err;
	err = -linoxs_errno(ENOSPC);
	pthread_mutex_lock(&lock);
	if (!load()) {
		err = -linoxs_errno(ENOTSUP);
		goto out;
	}
	for (int i = 0; i < MAX_WATCHES && !w; i++)
		if (!watches[i].stream)
			w = &watches[i];
	if (!w)
		goto out;
	w->id = id;
	clock_gettime(CLOCK_REALTIME, &w->since);
	w->last = w->since;
	free(w->root);
	w->root = strdup(real);
	w->root_len = strcmp(real, "/") ? strlen(real) : 0;
	CFStringRef s = p_CFStringCreateWithCString(NULL, real, kCFStringEncodingUTF8);
	CFArrayRef a = s ? p_CFArrayCreate(NULL, (const void **)&s, 1, p_array_callbacks) : NULL;
	FSEventStreamContext ctx = { .info = w };
	err = -linoxs_errno(EIO);
	if (a)
		w->stream = p_FSEventStreamCreate(NULL, on_events, &ctx, a,
			kFSEventStreamEventIdSinceNow, 0.01,
			kFSEventStreamCreateFlagUseCFTypes | kFSEventStreamCreateFlagUseExtendedData |
			kFSEventStreamCreateFlagNoDefer | kFSEventStreamCreateFlagFileEvents |
			kFSEventStreamCreateFlagIgnoreSelf);
	if (w->stream) {
		p_FSEventStreamSetDispatchQueue(w->stream, queue);
		if (p_FSEventStreamStart(w->stream)) {
			err = 0;
		} else {
			p_FSEventStreamInvalidate(w->stream);
			p_FSEventStreamRelease(w->stream);
			w->stream = NULL;
		}
	}
	if (a)
		p_CFRelease(a);
	if (s)
		p_CFRelease(s);
out:
	pthread_mutex_unlock(&lock);
	return err;
}

void os_watch_stop(unsigned int id)
{
	pthread_mutex_lock(&lock);
	for (int i = 0; i < MAX_WATCHES; i++) {
		struct watch *w = &watches[i];

		if (!w->stream || w->id != id)
			continue;
		p_FSEventStreamStop(w->stream);
		p_FSEventStreamInvalidate(w->stream);
		p_FSEventStreamRelease(w->stream);
		w->stream = NULL;
	}
	pthread_mutex_unlock(&lock);
}

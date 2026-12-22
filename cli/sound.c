// SPDX-License-Identifier: GPL-2.0
/*
 * Sound from the machine, played on the Mac (decision 0018). The keeper gets
 * S_SOUND frames from process 1: what PipeWire's pipe sink wrote, 48 kHz, two
 * channels, 32-bit float, from each of the machine's PipeWires (a stream
 * each: root's and, with systemd, each user's own). Core Audio's queue asks
 * for 10 ms at a time on a thread of its own; between the two is a ring for
 * each stream of at most 200 ms, beyond which the oldest is dropped, so that
 * sound never falls behind the picture. The streams are added together. The
 * queue starts with the first sound and pauses after 2 s without, so that an
 * environment that is quiet keeps nothing of the Mac's sound busy.
 *
 * LINOXS_SOUND=FILE (tests): the samples are added to FILE instead, and
 * each stream's to FILE.N too.
 */
#include <AudioToolbox/AudioToolbox.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"

#define RATE	48000
#define FRAME	8			/* two channels of float */
#define CHUNK	(RATE / 100 * FRAME)	/* 10 ms */
#define NBUF	4
#define RING	(RATE / 5 * FRAME)	/* 200 ms */
#define QUIET	200			/* chunks of silence before it pauses */

#define STREAMS	8

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct { char ring[RING]; size_t head, used; } st[STREAMS];	/* under lock */
static AudioQueueRef queue;
static int playing, quiet;		/* under lock */
static FILE *test, *tests[STREAMS];

static void fill(void *ud, AudioQueueRef q, AudioQueueBufferRef b)
{
	(void)ud;
	float *to = b->mAudioData;
	static float piece[CHUNK / sizeof(float)];
	size_t most = 0;

	memset(to, 0, CHUNK);
	pthread_mutex_lock(&lock);
	for (int s = 0; s < STREAMS; s++) {
		size_t n = st[s].used < CHUNK ? st[s].used : CHUNK;
		for (size_t k = 0; k < n; ) {
			size_t part = RING - st[s].head < n - k ? RING - st[s].head : n - k;
			memcpy((char *)piece + k, st[s].ring + st[s].head, part);
			st[s].head = (st[s].head + part) % RING;
			k += part;
		}
		st[s].used -= n;
		for (size_t i = 0; i < n / sizeof(float); i++)	/* mixed: added */
			to[i] += piece[i];
		if (n > most)
			most = n;
	}
	quiet = most ? 0 : quiet + 1;
	int pause = quiet >= QUIET && playing;
	if (pause)
		playing = 0;
	pthread_mutex_unlock(&lock);
	b->mAudioDataByteSize = CHUNK;
	AudioQueueEnqueueBuffer(q, b, 0, NULL);
	if (pause)
		AudioQueuePause(q);
}

static int open_queue(void)
{
	AudioStreamBasicDescription f = {
		.mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM,
		.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
		.mBytesPerPacket = FRAME, .mFramesPerPacket = 1, .mBytesPerFrame = FRAME,
		.mChannelsPerFrame = 2, .mBitsPerChannel = 32,
	};
	if (AudioQueueNewOutput(&f, fill, NULL, NULL, NULL, 0, &queue))
		return -1;
	for (int i = 0; i < NBUF; i++) {
		AudioQueueBufferRef b;
		if (AudioQueueAllocateBuffer(queue, CHUNK, &b))
			return -1;
		memset(b->mAudioData, 0, CHUNK);
		b->mAudioDataByteSize = CHUNK;
		AudioQueueEnqueueBuffer(queue, b, 0, NULL);
	}
	return 0;
}

void sound_play(unsigned s, const char *p, size_t n)
{
	static int failed;

	if (failed || !n || s >= STREAMS)
		return;
	if (!test && getenv("LINOXS_SOUND") && !(test = fopen(getenv("LINOXS_SOUND"), "a")))
		failed = 1;
	if (test) {
		fwrite(p, 1, n, test);
		fflush(test);
		if (!tests[s])
			tests[s] = fopen(xasprintf("%s.%u", getenv("LINOXS_SOUND"), s), "a");
		if (tests[s]) {
			fwrite(p, 1, n, tests[s]);
			fflush(tests[s]);
		}
		return;
	}
	if (!queue && open_queue()) {
		fprintf(stderr, "linoxs: the Mac's sound cannot be used; sound from Linux is lost\n");
		failed = 1;
		return;
	}
	n -= n % FRAME;
	if (n > RING) {
		p += n - RING;
		n = RING;
	}
	pthread_mutex_lock(&lock);
	if (st[s].used + n > RING) {		/* the oldest goes */
		size_t drop = st[s].used + n - RING;
		st[s].head = (st[s].head + drop) % RING;
		st[s].used -= drop;
	}
	for (size_t k = 0; k < n; ) {
		size_t at = (st[s].head + st[s].used) % RING, part = RING - at < n - k ? RING - at : n - k;
		memcpy(st[s].ring + at, p + k, part);
		st[s].used += part;
		k += part;
	}
	quiet = 0;
	int start = !playing;
	playing = 1;
	pthread_mutex_unlock(&lock);
	if (start)
		AudioQueueStart(queue, NULL);
}

/*
 * The microphone, while a Linux program records (process 1 asks with S_MIC,
 * arg 1, and stops with 0). Core Audio's input queue gives 10 ms at a time on
 * its thread, which writes them to a pipe that the keeper's loop reads and
 * sends on as S_MIC_DATA. macOS asks the user the first time; without leave,
 * what comes is silence.
 *
 * LINOXS_MIC=FILE (tests): FILE's samples in place of the microphone, at the
 * same pace, then silence.
 */
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

static AudioQueueRef inq;
static int mic_pipe[2] = { -1, -1 };
static pthread_t test_thread;
static volatile int test_on;

int sound_mic_fd(void)
{
	if (mic_pipe[0] < 0) {
		if (pipe(mic_pipe))
			return -1;
		for (int i = 0; i < 2; i++) {
			fcntl(mic_pipe[i], F_SETFL, O_NONBLOCK);
			fcntl(mic_pipe[i], F_SETFD, FD_CLOEXEC);
		}
	}
	return mic_pipe[0];
}

static void got(void *ud, AudioQueueRef q, AudioQueueBufferRef b, const AudioTimeStamp *t,
		UInt32 n, const AudioStreamPacketDescription *d)
{
	(void)ud, (void)t, (void)n, (void)d;
	if (b->mAudioDataByteSize && write(mic_pipe[1], b->mAudioData, b->mAudioDataByteSize) < 0)
		;			/* full: this piece is lost */
	AudioQueueEnqueueBuffer(q, b, 0, NULL);
}

static void *from_file(void *path)
{
	FILE *f = fopen(path, "rb");
	static char b[CHUNK];
	struct timespec next;

	clock_gettime(CLOCK_MONOTONIC, &next);
	while (test_on) {
		size_t n = f ? fread(b, 1, CHUNK, f) : 0;
		memset(b + n, 0, CHUNK - n);
		if (write(mic_pipe[1], b, CHUNK) < 0)
			;
		/* by the clock, as a microphone is: sleeps on their own run late */
		next.tv_nsec += 10000000;
		if (next.tv_nsec >= 1000000000) {
			next.tv_sec++;
			next.tv_nsec -= 1000000000;
		}
		struct timespec now, d;
		clock_gettime(CLOCK_MONOTONIC, &now);
		long long ns = (next.tv_sec - now.tv_sec) * 1000000000LL + next.tv_nsec - now.tv_nsec;
		if (ns > 0) {
			d.tv_sec = ns / 1000000000;
			d.tv_nsec = ns % 1000000000;
			nanosleep(&d, NULL);
		}
	}
	if (f)
		fclose(f);
	return NULL;
}

void sound_mic(int on)
{
	const char *test = getenv("LINOXS_MIC");

	if (sound_mic_fd() < 0)
		return;
	if (test) {
		if (on && !test_on) {
			test_on = 1;
			pthread_create(&test_thread, NULL, from_file, (void *)test);
		} else if (!on && test_on) {
			test_on = 0;
			pthread_join(test_thread, NULL);
		}
		return;
	}
	if (!on) {
		if (inq)
			AudioQueueDispose(inq, true);	/* the Mac's indicator goes out */
		inq = NULL;
		return;
	}
	if (inq)
		return;
	AudioStreamBasicDescription f = {
		.mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM,
		.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked,
		.mBytesPerPacket = FRAME, .mFramesPerPacket = 1, .mBytesPerFrame = FRAME,
		.mChannelsPerFrame = 2, .mBitsPerChannel = 32,
	};
	if (AudioQueueNewInput(&f, got, NULL, NULL, NULL, 0, &inq)) {
		fprintf(stderr, "linoxs: the Mac's microphone cannot be used\n");
		inq = NULL;
		return;
	}
	for (int i = 0; i < NBUF; i++) {
		AudioQueueBufferRef b;
		if (!AudioQueueAllocateBuffer(inq, CHUNK, &b))
			AudioQueueEnqueueBuffer(inq, b, 0, NULL);
	}
	if (AudioQueueStart(inq, NULL)) {
		fprintf(stderr, "linoxs: the Mac's microphone cannot be started\n");
		AudioQueueDispose(inq, true);
		inq = NULL;
	}
}

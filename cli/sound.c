// SPDX-License-Identifier: GPL-2.0
/*
 * Sound from the machine, played on the Mac (decision 0018). The keeper gets
 * S_SOUND frames from process 1: what PipeWire's pipe sink wrote, 48 kHz, two
 * channels, 32-bit float. Core Audio's queue asks for 10 ms at a time on a
 * thread of its own; between the two is a ring of at most 200 ms, beyond which
 * the oldest is dropped, so that sound never falls behind the picture. The
 * queue starts with the first sound and pauses after 2 s without, so that an
 * environment that is quiet keeps nothing of the Mac's sound busy.
 *
 * LINOXS_SOUND=FILE (tests): the samples are added to FILE instead.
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

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char ring[RING];
static size_t head, used;		/* under lock */
static AudioQueueRef queue;
static int playing, quiet;		/* under lock */
static FILE *test;

static void fill(void *ud, AudioQueueRef q, AudioQueueBufferRef b)
{
	(void)ud;
	char *to = b->mAudioData;
	size_t n;

	pthread_mutex_lock(&lock);
	n = used < CHUNK ? used : CHUNK;
	for (size_t k = 0; k < n; ) {
		size_t part = RING - head < n - k ? RING - head : n - k;
		memcpy(to + k, ring + head, part);
		head = (head + part) % RING;
		k += part;
	}
	used -= n;
	quiet = n ? 0 : quiet + 1;
	int pause = quiet >= QUIET && playing;
	if (pause)
		playing = 0;
	pthread_mutex_unlock(&lock);
	memset(to + n, 0, CHUNK - n);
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

void sound_play(const char *p, size_t n)
{
	static int failed;

	if (failed || !n)
		return;
	if (!test && getenv("LINOXS_SOUND") && !(test = fopen(getenv("LINOXS_SOUND"), "a")))
		failed = 1;
	if (test) {
		fwrite(p, 1, n, test);
		fflush(test);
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
	if (used + n > RING) {		/* the oldest goes */
		size_t drop = used + n - RING;
		head = (head + drop) % RING;
		used -= drop;
	}
	for (size_t k = 0; k < n; ) {
		size_t at = (head + used) % RING, part = RING - at < n - k ? RING - at : n - k;
		memcpy(ring + at, p + k, part);
		used += part;
		k += part;
	}
	quiet = 0;
	int start = !playing;
	playing = 1;
	pthread_mutex_unlock(&lock);
	if (start)
		AudioQueueStart(queue, NULL);
}

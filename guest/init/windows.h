/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Between the relay in the machine (windows.c) and the Wayland compositor on
 * the Mac (window/). Frames both ways: a header, then LEN bytes. The relay
 * knows nothing of Wayland's messages. It passes on what they cannot carry
 * across: file descriptors, which get numbers here. Both ends are
 * little-endian, so these are plain structs.
 */
#ifndef LINOXS_WINDOWS_H
#define LINOXS_WINDOWS_H

#include <stdint.h>

struct win_frame {
	uint32_t type, id, arg, len;
};

#define WIN_MAX (4 << 20)	/* the longest frame */

enum {
	/* Both ways. id: client */
	W_DATA = 1,	/* bytes of its Wayland connection */
	W_GONE,		/* the connection has ended, or should */

	/* From the machine */
	W_CLIENT,	/* id: a new client */
	W_MEMORY,	/* arg: client, which has sent descriptor `id`, a piece of
			 * shared memory. Payload: uint64_t size, then the number
			 * of each page (uint32_t), in the memory file. Before the
			 * bytes of the message that it belongs to. Again after
			 * W_AGAIN, arg 0 */
	W_PIPE,		/* arg: client, which has sent `id`, the writing end of a pipe */
	W_READ,		/* payload: what came out of pipe `id`; none: its end */

	/* From the Mac */
	W_AGAIN,	/* memory `id` has grown to the size in the payload (uint64_t) */
	W_CLOSE,	/* descriptor `id` is not needed any more */
	W_WRITE,	/* payload: for pipe `id`; none: close it */
	/* A descriptor for client `arg`, with the next W_DATA for it: */
	W_FILE,		/* a file with the payload as its contents */
	W_NEW_PIPE,	/* the writing end of a new pipe; `id`, from 1 << 31, for W_READ */
	W_PASS,		/* descriptor `id`, which another client sent */
	W_END,		/* no windows are left: end the program */

	/* Both ways */
	W_ICON,		/* from the Mac: payload, an app_id. Back: its icon, a PNG
			 * or SVG file; no payload: there is none */
};

#endif

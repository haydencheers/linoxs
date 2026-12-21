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
	W_CLIENT,	/* id: a new client; arg: its process */
	W_MEMORY,	/* arg: client, which has sent descriptor `id`, a piece of
			 * shared memory. Payload: uint64_t size, then the number
			 * of each page (uint32_t), in the memory file. Before the
			 * bytes of the message that it belongs to. Again after
			 * W_AGAIN, arg 0 */
	W_PIPE,		/* arg: client, which has sent `id`, the writing end of a pipe */
	W_READ,		/* payload: what came out of pipe `id`; none: its end */

	/* From the Mac */
	W_AGAIN,	/* memory `id` has grown to the size in the payload (uint64_t) */
	W_CLOSE,	/* descriptor `id` is not needed any more; W_GPU_IDS: nor
			 * any other that linoxs-gpu has asked for */
	W_WRITE,	/* payload: for pipe `id`; none: close it */
	/* A descriptor for client `arg`, with the next W_DATA for it: */
	W_FILE,		/* a file with the payload as its contents */
	W_NEW_PIPE,	/* the writing end of a new pipe; `id`, from 1 << 31, for W_READ */
	W_PASS,		/* descriptor `id`, which another client sent */
	W_END,		/* no windows are left: end the program */

	/* The first frame, and W_ICON the second, so that the Mac's program can
	 * take on their name and icon before it shows anything. Payload: that
	 * of the program's .desktop file, if it has one. Strings, each with its
	 * 0: the file's name without .desktop, Name, Categories, the number of words in
	 * Exec, these words, then the name of each action */
	W_APP,
	/* From the Mac: start action `id` of W_APP, from 1; 0: Exec itself.
	 * With a payload: these words instead (each with its 0), as from Exec
	 * with files, which W_APP gives after a word "\001": MimeType, then the
	 * number of words in Exec, then these, %f, %F, %u and %U kept */
	W_RUN,

	/* Both ways */
	W_BUS,		/* bytes of a connection to the session's D-Bus, after its
			 * Hello and with the name com.canonical.AppMenu.Registrar.
			 * None, from the machine: there is one */
	W_ICON,		/* from the Mac: payload, an app_id. Back: its icon, a PNG
			 * or SVG file; no payload: there is none */

	/* For programs that draw with the GPU (gpu/main.c). Their connections
	 * are clients too, of another socket; linoxs-window passes these on. */
	W_GPU,		/* from the machine: id: a new client; arg: its process */
	/* From the Mac. Descriptor `id` is from W_GPU_IDS: */
	W_ALLOC,	/* make memory; payload: its size (uint64_t). Back: W_MEMORY */
	W_GIVE,		/* `id` for client `arg`, with its next W_DATA; it stays */
	W_EVENT,	/* a new eventfd for client `arg`, likewise */
	W_SIGNAL,	/* make that readable, and forget it */

	/* Both ways */
	W_X11,		/* from the machine: a program wants X11. Back: pieces of
			 * x11.tar (tools/guest/x11.sh); an empty one is the end */

	/* From the machine */
	W_OPEN,		/* payload: a link that a program wants opened */

	/* Both ways. From the machine: a program of its own (another .desktop
	 * entry) has connected, and waits, held; for its own Mac app, start
	 * `linoxs gui -e LINOXS_ADOPT=PATH NAME WORDS...`, whose relay takes
	 * it from PATH. id: which; arg: its process; payload: PATH, then the
	 * words of its command line, each with its 0. From the Mac: id is not
	 * to be, keep it here. Unasked for after 20 s, it stays here too. */
	W_SPLIT,

	/* Both ways. From the Mac: names for files that it is about to copy
	 * into ~/Dropped (as linoxs cp), each 'f' or 'd' then the name, with
	 * its 0. Back, the same id: "UID:GID" of the program, then the path of
	 * each, made empty; an empty one: not to be */
	W_DROP,
};

#define W_GPU_IDS 0xc0000000u

/* Where Homebrew's mesa has its Vulkan driver on Metal. LINOXS_GPU_DRIVER: another */
#define GPU_DRIVER "/opt/homebrew/opt/mesa/lib/libvulkan_kosmickrisp.dylib"

#endif

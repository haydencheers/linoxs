/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Sessions: how several programs, each with its own terminal or pipes, share
 * one running environment (decision 0008). The same frames go over two hops:
 *
 *   linoxs run (client) <-unix socket-> keeper <-the VM's fds 0, 1-> init
 *
 * The keeper is a process of the linoxs CLI that owns the VM. It gives each
 * client's program an id and otherwise only passes frames on. Both ends are
 * arm64 little-endian on one machine, so frames are plain structs.
 *
 * Flow control is end to end: a side may send SES_WINDOW bytes of a stream,
 * and more only as the other side reports bytes used (S_WINDOW). So a reader
 * that stops holds up its own stream only, and every buffer has a limit.
 */
#ifndef LINOXS_SESSION_H
#define LINOXS_SESSION_H

#include <stdint.h>

struct ses_frame {
	uint32_t id;		/* program; 0 between client and keeper */
	uint32_t type;
	uint32_t arg;
	uint32_t len;		/* payload bytes that follow */
};

#define SES_WINDOW	(256 * 1024)
#define SES_CHUNK	(32 * 1024)
#define SES_MAX		(2 * 1024 * 1024)	/* the largest payload (S_OPEN) */

enum {
	/* client -> init */
	S_OPEN = 1,	/* start a program. Payload: strings, each ending in NUL:
			 * "A" argument, "E" NAME=VALUE, "U" user, "W" directory, "P" see person.c.
			 * arg: SES_TTY, SES_TTY_ERR */
	S_EOF,		/* end of the program's stdin */
	S_SIGNAL,	/* arg: Linux signal number, to the program's group */
	S_SIZE,		/* arg: rows << 16 | columns */
	S_CLOSE,	/* the client has gone (from the keeper) */
	S_SHUTDOWN,	/* end every program and power off (from the keeper) */
	/* both ways */
	S_DATA,		/* arg: stream, 0-2 */
	S_WINDOW,	/* arg: stream; payload: uint32_t, bytes used */
	/* init -> client */
	S_EXIT,		/* arg: exit status, 128+N for signal N. Payload: uint64_t,
			 * programs_stamp() */
	S_READY,	/* init is up (to the keeper) */
	/* client <-> keeper only */
	S_HELLO,	/* keeper: this connection is being served */
	S_KEEP,		/* client: stay up with no program running; answered
			 * with S_READY once init is up */
	S_STOP,		/* client: shut down; the connection closes after */
	S_INFO,		/* client: asks; keeper: struct ses_info */
	S_FAIL,		/* keeper: text for the user; the program is lost */
	/* Containers (decision 0012): a main program, which the keeper runs */
	S_MAIN,		/* client -> keeper: start it (payload as S_OPEN), or, with
			 * no payload, only attach to it. arg: SES_* below */
	S_STARTED,	/* init -> client, if SES_REPORT. arg: 0, or the exit status
			 * of a program that could not be run */
	S_WAIT,		/* client -> keeper: send S_EXIT when the container ends */
	S_MEMORY,	/* client -> keeper: asks for a descriptor of the machine's
			 * memory; the answer, with it or not, carries it */
	S_PAUSE,	/* client -> keeper, and back when done. arg: 1, or 0: go on */
	S_LINK,		/* init -> client, if SES_LINKS. Payload: a link that a
			 * program wants opened */
	S_SOUND,	/* init -> keeper, id 0: samples to play, 48 kHz, two
			 * channels, 32-bit float (decision 0018). arg: which
			 * PipeWire's, 0 to 7: the keeper mixes them */
	S_MIC,		/* init -> keeper, id 0: arg 1, a program records; 0, none */
	S_MIC_DATA,	/* keeper -> init, id 0: samples from the microphone, as S_SOUND */
	S_PORT,		/* init -> keeper, id 0: a TCP port is listened on (arg:
			 * the port | 1 << 16) or not any more (arg: the port),
			 * for the Mac's localhost (ports.c, plan R.2) */
	S_GRANT,	/* client -> keeper: hostfs may reach a Mac folder from now
			 * on (decision 0023). Payload: "rw " or "ro ", the path
			 * as realpath() gives it. Answered S_GRANT, arg 1: done */
};

#define SES_TTY		1	/* stdin and stdout are a terminal */
#define SES_TTY_ERR	2	/* and so is stderr */
#define SES_REPORT	4	/* say S_STARTED */
#define SES_QUIET	8	/* keeper: the client goes after S_STARTED */
#define SES_HOLD_IN	16	/* keeper: stdin stays open whatever clients do */

#define SES_GPU		64	/* with SES_WINDOWS: the Mac has linoxs-gpu */
#define SES_APPS	128	/* no program: tell of all that have windows */
#define SES_OWN		256	/* one of init's own programs (own.c) */
#define SES_NO_LOGIN	512	/* it sees to that itself (sshd) */
#define SES_LINKS	1024	/* the client opens links: $BROWSER shall lead to it */
#define SES_WINDOWS	32	/* stdin and stdout are for windows.h, not the program */

/* S_SIGNAL's arg: the signal, and: */
#define SES_ONE		0x100	/* for the program only, not its group */
/* S_SHUTDOWN's and S_STOP's arg: 0, or 1 + the seconds that programs get
 * (SES_FOREVER: as long as they want). S_STOP's payload: struct ses_stop. */
#define SES_FOREVER	0xffffffffu
#define SES_SYSTEMD_STOP	60	/* instead of 5 s, if systemd runs */

struct ses_stop {
	int32_t signal;		/* for the main program */
	int32_t keep;		/* despite --rm: it is started again */
};

struct ses_info {
	int32_t vm_pid;
	int32_t programs;
	int32_t keep;
};

#endif

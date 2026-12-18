/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LINOXS_INIT_H
#define LINOXS_INIT_H

void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* In a forked child whose fds 0-2 are set up: become the program. CWD ""
 * means the user's home directory, NULL means stay. */
void become(char **argv, char **env, const char *user, const char *cwd)
	__attribute__((noreturn));

/* Power off; STATUS becomes linoxs-vm's exit status. */
void finish(int status);

/* sessions.c: serve programs until told to stop. */
void serve_sessions(void) __attribute__((noreturn));

#endif

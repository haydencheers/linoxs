// SPDX-License-Identifier: GPL-2.0
/*
 * Copying from a terminal program (plan G.10): tmux, Neovim, Helix and others
 * copy by writing ESC ] 52 ; c ; BASE64 BEL to the terminal, which then puts
 * the text on the clipboard. The Mac's Terminal does not; iTerm2, kitty,
 * WezTerm and Ghostty do, each with a setting of its own.
 *
 * So in the Mac's Terminal (TERM_PROGRAM=Apple_Terminal) linoxs looks for it
 * in what a program with a terminal writes, and gives the text to pbcopy. It
 * goes on to the terminal as before, which ignores it. Elsewhere the terminal
 * decides. LINOXS_OSC52=1: always; 0: never. Reading the clipboard (a "?"
 * in place of the text) is never answered: a program in an environment does
 * not get to read the Mac's clipboard that way.
 *
 * LINOXS_OSC52_FILE=PATH (tests): the text is written there, not to pbcopy.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.h"

#define MAX_COPY (4 << 20)	/* bytes of base64; more is not copied */

static int on = -1;
static int state;		/* 0 text, 1 after ESC, 2 in an OSC, 3 ESC in it */
static char *got;
static size_t len;
static int skip;		/* this OSC is not 52, or too long */

static int wanted(void)
{
	if (on < 0) {
		const char *v = getenv("LINOXS_OSC52"), *t = getenv("TERM_PROGRAM");
		on = v ? strcmp(v, "0") != 0 : (t && !strcmp(t, "Apple_Terminal")) || getenv("LINOXS_OSC52_FILE");
	}
	return on;
}

static int b64(int c)
{
	return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
	       c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

static void copy(const char *s, size_t n)
{
	/* 52;Pc;Pd: Pc is which selections, Pd the text */
	if (n < 3 || memcmp(s, "52;", 3))
		return;
	const char *d = memchr(s + 3, ';', n - 3);
	if (!d)
		return;
	d++;
	size_t dn = (size_t)(s + n - d);
	if (dn == 1 && *d == '?')
		return;		/* a question: not answered */
	char *text = malloc(dn * 3 / 4 + 4);
	size_t tn = 0;
	unsigned acc = 0;
	int bits = 0;
	if (!text)
		return;
	for (size_t i = 0; i < dn; i++) {
		int v = b64((unsigned char)d[i]);
		if (d[i] == '=')
			break;
		if (v < 0) {
			free(text);
			return;
		}
		acc = acc << 6 | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			text[tn++] = (char)(acc >> bits & 0xff);
		}
	}

	const char *file = getenv("LINOXS_OSC52_FILE");
	if (file) {
		FILE *f = fopen(file, "w");
		if (f) {
			fwrite(text, 1, tn, f);
			fclose(f);
		}
		free(text);
		return;
	}
	int p[2];
	if (pipe(p)) {
		free(text);
		return;
	}
	pid_t pid = fork();
	if (pid == 0) {
		dup2(p[0], 0);
		close(p[0]);
		close(p[1]);
		int null = open("/dev/null", O_WRONLY);
		dup2(null, 1);
		dup2(null, 2);
		setenv("LANG", "en_US.UTF-8", 1);	/* the text is UTF-8 */
		setenv("LC_ALL", "en_US.UTF-8", 1);
		execl("/usr/bin/pbcopy", "pbcopy", (char *)NULL);
		_exit(127);
	}
	close(p[0]);
	if (pid > 0)
		(void)!write(p[1], text, tn);
	close(p[1]);
	if (pid > 0)
		waitpid(pid, NULL, 0);
	free(text);
}

void osc52_scan(const char *p, size_t n)
{
	if (!wanted())
		return;
	for (size_t i = 0; i < n; i++) {
		char c = p[i];
		switch (state) {
		case 0:
			if (c == '\033')
				state = 1;
			break;
		case 1:
			if (c == ']') {
				state = 2;
				len = 0;
				skip = 0;
			} else {
				state = c == '\033';
			}
			break;
		case 2:
		case 3:
			if (c == '\a' || (state == 3 && c == '\\')) {
				if (!skip)
					copy(got, len);
				state = 0;
				break;
			}
			if (state == 3) {	/* ESC and something else: a new sequence */
				state = c == ']' ? 2 : 0;
				len = 0;
				skip = 0;
				break;
			}
			if (c == '\033') {
				state = 3;
				break;
			}
			if (skip)
				break;
			if (len < 3 && c != "52;"[len]) {
				skip = 1;	/* a title or the like */
				break;
			}
			if (len >= MAX_COPY) {
				skip = 1;
				break;
			}
			if (!got && !(got = malloc(MAX_COPY))) {
				skip = 1;
				break;
			}
			got[len++] = c;
			break;
		}
	}
}

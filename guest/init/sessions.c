// SPDX-License-Identifier: GPL-2.0
/*
 * The guest end of an environment's sessions (session.h): pid 1 starts each
 * program it is asked to, on a pty or on pipes, and carries its input,
 * output, signals and exit status. fds 0 and 1 are the channel to the Mac
 * (/dev/hostfd0 and 1), fd 2 is the environment's log.
 */
#define _GNU_SOURCE
#include <limits.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "init.h"
#include "session.h"

#define MAX_SESSIONS 256

struct session {
	uint32_t id;
	pid_t pid;
	int tty;
	int fd[3];		/* our ends of the program's 0-2; -1: closed */
	uint32_t credit[3];	/* 1, 2: how much more we may send */
	char *in;		/* stdin not yet taken by the program */
	size_t in_len;
	int in_eof;
	int exited, status;
	int hold;		/* -1, or: with it open, logind's session lasts */
	int report;		/* -1, or: closed by exec, or says why not */
	long long exit_ms;
	int links;		/* SES_LINKS */
};

static struct session *ses[MAX_SESSIONS];

static long long now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

long long sysd_now(void)
{
	return now_ms();
}

static int write_all(int fd, const void *p, size_t n)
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

/* The keeper always reads, so this cannot block for long. */
static void send_frame(uint32_t id, uint32_t type, uint32_t arg, const void *p, uint32_t len)
{
	static char buf[sizeof(struct ses_frame) + SES_CHUNK];
	struct ses_frame f = { id, type, arg, len };

	memcpy(buf, &f, sizeof(f));
	if (len)
		memcpy(buf + sizeof(f), p, len);
	write_all(1, buf, sizeof(f) + len);
}

static void close_stream(struct session *s, int i)
{
	int fd = s->fd[i];

	if (fd < 0)
		return;
	s->fd[i] = -1;
	for (int k = 0; k < 3; k++)
		if (s->fd[k] == fd)
			return;		/* the pty master serves 0 and 1 */
	close(fd);
}

static struct session *find(uint32_t id)
{
	for (int i = 0; i < MAX_SESSIONS; i++)
		if (ses[i] && ses[i]->id == id)
			return ses[i];
	return NULL;
}

static void nonblock(int fd)
{
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
}

static char **push(char **v, int *n, char *s)
{
	v = realloc(v, (size_t)(*n + 2) * sizeof(*v));
	v[(*n)++] = s;
	v[*n] = NULL;
	return v;
}

/*
 * Links from programs without a window ($BROWSER): a pipe that all may write to,
 * and a program that does. They go to the latest client that takes them, not to
 * the one that the program began with: under tmux that may have gone long ago.
 */
#define LINKS "/dev/linoxs"
static int links_fd = -1;

static void make_links(void)
{
	static const char prog[] = "#!/bin/sh\nfor u; do\n"
		"\t[ ${#u} -le 4000 ] && printf '%s\\n' \"$u\" >" LINKS "/links || exit 1\ndone\n";

	if (links_fd >= 0)
		return;
	mkdir(LINKS, 0755);
	chmod(LINKS, 0755);
	if (mkfifo(LINKS "/links", 0622) && errno != EEXIST)
		return;
	chmod(LINKS "/links", 0622);
	int fd = open(LINKS "/open-on-mac", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
	if (fd < 0)
		return;
	int bad = write(fd, prog, sizeof(prog) - 1) != (ssize_t)sizeof(prog) - 1 || fchmod(fd, 0755);
	close(fd);
	if (!bad)
		links_fd = open(LINKS "/links", O_RDWR | O_NONBLOCK | O_CLOEXEC);
}

static void read_links(void)
{
	static char b[8192];
	static size_t n;
	ssize_t r = read(links_fd, b + n, sizeof(b) - n);
	struct session *to = NULL;

	if (r <= 0)
		return;
	n += (size_t)r;
	for (int i = 0; i < MAX_SESSIONS; i++)
		if (ses[i] && ses[i]->links && (!to || ses[i]->id > to->id))
			to = ses[i];
	for (char *e; (e = memchr(b, '\n', n)); ) {
		if (to && e != b)
			send_frame(to->id, S_LINK, 0, b, (uint32_t)(e - b));
		n -= (size_t)(e + 1 - b);
		memmove(b, e + 1, n);
	}
	if (n == sizeof(b))
		n = 0;
}

/*
 * Sound (decision 0018): PipeWire's pipe sink writes what is played to a pipe
 * that we read, and the keeper plays it on the Mac. The setting for PipeWire
 * goes where it looks, once it is installed; a session may install it.
 */
#define SOUND_CONF "/etc/pipewire/pipewire.conf.d/50-linoxs.conf"
static int sound_fd = -1;	/* /dev/linoxs/sound-out: stream 0, of PipeWires set up before */
#define SOUND_PIPE "linoxs-sound-out"	/* in each PipeWire's own folder */
#define MAX_SOUND 8
static struct { int fd; dev_t dev; ino_t ino; } sounds[MAX_SOUND];	/* streams 1 on */
static long long sound_scanned, sound_eager;	/* until then, look often */

/*
 * The microphone: PipeWire's pipe source reads /dev/linoxs/sound-in, but only
 * while a program records. So we keep that pipe full of silence while none
 * does: when there is room in it, one has begun, and the keeper starts the
 * Mac's microphone; when nothing has been taken out of it for a second, none
 * records any more. (Not "when it is full": PipeWire keeps some in it.)
 */
/* PipeWire takes all that is in the pipe at once into a buffer of its own, of
 * which it wants 170 ms; with more or less it plays faster or slower to get
 * there, and the pitch is off (decision 0018). So the pipe is as small as it
 * can be, and what was in it comes off what the Mac sends first. */
#define MIC_RATE (48000 * 8)	/* bytes a second */
static int mic_fd = -1, mic_on, mic_size, mic_q;
static long long mic_read_at, mic_written, mic_began;
static long mic_owed;		/* LONG_MIN: the first sound has not come */

static void mic_fill(void)
{
	static const char z[4096];
	static char old[4096];

	while (read(mic_fd, old, sizeof(old)) > 0)
		;		/* what the last recording left */
	while (write(mic_fd, z, sizeof(z)) > 0)
		;
	ioctl(mic_fd, FIONREAD, &mic_size);
}

static void make_mic(void)
{
	if (mkfifo(LINKS "/sound-in", 0666) && errno != EEXIST)
		return;
	chmod(LINKS "/sound-in", 0666);
	mic_fd = open(LINKS "/sound-in", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (mic_fd < 0)
		return;
	fcntl(mic_fd, F_SETPIPE_SZ, 4096);	/* rounded up to a page */
	mic_fill();
}

/* After each wait: has recording begun or ended? */
static void mic_check(void)
{
	int q = 0;

	if (mic_fd < 0 || ioctl(mic_fd, FIONREAD, &q))
		return;
	if (!mic_on && q < mic_size) {
		mic_on = 1;
		mic_q = q;
		mic_written = 0;
		mic_owed = LONG_MIN;
		mic_began = now_ms();
		mic_read_at = now_ms();
		send_frame(0, S_MIC, 1, NULL, 0);
		return;
	}
	if (!mic_on)
		return;
	if (mic_q + mic_written > q)	/* some has been taken */
		mic_read_at = now_ms();
	mic_q = q;
	mic_written = 0;
	if (now_ms() - mic_read_at > 1000) {
		mic_on = 0;
		send_frame(0, S_MIC, 0, NULL, 0);
		mic_fill();
	}
}

static void mic_data(const char *p, uint32_t n)
{
	static const char z[4096];
	ssize_t w;

	if (!mic_on)
		return;
	if (mic_owed == LONG_MIN) {
		/* The silence that was in the pipe, less the time the Mac took
		 * to begin: whole frames */
		mic_owed = mic_size - (now_ms() - mic_began) * (MIC_RATE / 1000);
		mic_owed -= mic_owed % 8;
		for (long add = -mic_owed; add > 0; add -= w) {
			w = write(mic_fd, z, add < (long)sizeof(z) ? (size_t)add : sizeof(z));
			if (w <= 0)
				break;
			mic_written += w;
		}
		if (mic_owed < 0)
			mic_owed = 0;
	}
	if (mic_owed) {
		uint32_t drop = n < (uint32_t)mic_owed ? n : (uint32_t)mic_owed;
		p += drop;
		n -= drop;
		mic_owed -= drop;
	}
	w = n ? write(mic_fd, p, n) : 0;	/* if full, PipeWire is behind: lost */
	if (w > 0)
		mic_written += w;
}

static void make_sound(void)
{
	static const char conf[] =
		"# linoxs: what Linux plays goes to the Mac (decision 0018). Made by linoxs;\n"
		"# remove it, and linoxs makes it again.\n"
		"context.modules = [\n"
		"  { name = libpipewire-module-pipe-tunnel\n"
		/* where it runs: its own pipe for each PipeWire (see scan_sound) */
		"    args = { tunnel.mode = sink pipe.filename = \"" SOUND_PIPE "\"\n"
		"      audio.format = F32LE audio.rate = 48000 audio.channels = 2 audio.position = [ FL FR ]\n"
		"      node.name = linoxs-mac node.description = \"The Mac\" stream.props = { priority.session = 2000 } } }\n"
		/* the microphone: Mac's, asked for only while a program records */
		"  { name = libpipewire-module-pipe-tunnel\n"
		"    args = { tunnel.mode = source pipe.filename = \"" LINKS "/sound-in\"\n"
		"      audio.format = F32LE audio.rate = 48000 audio.channels = 2 audio.position = [ FL FR ]\n"
		"      node.name = linoxs-mac-mic node.description = \"The Mac\" stream.props = { priority.session = 2100 } } }\n"
		" ]\n";

	if (sound_fd < 0) {
		mkdir(LINKS, 0755);
		chmod(LINKS, 0755);
		/* PipeWire opens it to read and write; all may play */
		if (mkfifo(LINKS "/sound-out", 0666) && errno != EEXIST)
			return;
		chmod(LINKS "/sound-out", 0666);
		sound_fd = open(LINKS "/sound-out", O_RDWR | O_NONBLOCK | O_CLOEXEC);
		make_mic();
	}
	/* The environment's files: under /newroot while it is being set up */
	const char *r = access("/newroot/usr", F_OK) ? "" : "/newroot";
	char path[128];
	snprintf(path, sizeof(path), "%s/usr/bin/pipewire", r);
	if (sound_fd < 0 || access(path, X_OK))
		return;
	/* Users' own PipeWire (with systemd) runs in their /run/user/UID */
	static const char unit[] = "# linoxs (decision 0018): PipeWire's pipe to the Mac is in this folder\n"
				   "[Service]\nWorkingDirectory=%t\n";
	snprintf(path, sizeof(path), "%s/etc/systemd/user/pipewire.service.d/50-linoxs.conf", r);
	if (access(path, F_OK)) {
		char dir[128];
		snprintf(dir, sizeof(dir), "%s/etc/systemd", r);
		mkdir(dir, 0755);
		snprintf(dir, sizeof(dir), "%s/etc/systemd/user", r);
		mkdir(dir, 0755);
		snprintf(dir, sizeof(dir), "%s/etc/systemd/user/pipewire.service.d", r);
		mkdir(dir, 0755);
		int u = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		if (u >= 0) {
			if (write(u, unit, sizeof(unit) - 1) < 0)
				unlink(path);
			close(u);
		}
	}
	snprintf(path, sizeof(path), "%s" SOUND_CONF, r);
	char was[sizeof(conf) + 1];
	int old = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t got = old < 0 ? -1 : read(old, was, sizeof(was));
	if (old >= 0)
		close(old);
	if (got == (ssize_t)sizeof(conf) - 1 && !memcmp(was, conf, sizeof(conf) - 1))
		return;			/* as it should be; else ours of before */
	snprintf(path, sizeof(path), "%s/etc/pipewire", r);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s/etc/pipewire/pipewire.conf.d", r);
	mkdir(path, 0755);
	snprintf(path, sizeof(path), "%s" SOUND_CONF, r);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		if (write(fd, conf, sizeof(conf) - 1) < 0)
			unlink(path);
		close(fd);
	}
}

/*
 * Without systemd, nothing starts PipeWire: we do, once it is installed, one for
 * the whole environment and open to all its users, and each session is told
 * where it is. With systemd, each user's own systemd starts one, as the
 * distribution means it to, but not for root (ConditionUser=!root in its
 * units): there ours is for root's sessions only. The setting above is the
 * same for all, and names a pipe in the folder PipeWire runs in: ours in
 * /run/linoxs-sound, a user's in /run/user/UID (a systemd drop-in). Each is
 * read on its own and sent as a stream of its own; the keeper mixes them.
 */
#define SOUND_RUN "/run/linoxs-sound"
static pid_t sound_pids[3];

static void sound_ended(pid_t p)
{
	for (int i = 0; i < 3; i++)
		if (sound_pids[i] == p)
			sound_pids[i] = 0;
}

static void wait_for(const char *path)
{
	for (int i = 0; i < 200 && access(path, F_OK); i++)
		usleep(10000);
}

static void start_sound(void)
{
	static const char *const prog[3] = { "/usr/bin/pipewire", "/usr/bin/wireplumber", "/usr/bin/pipewire-pulse" };
	static const char *const ready[3] = { SOUND_RUN "/pipewire-0", NULL, SOUND_RUN "/pulse/native" };

	/* With systemd we are not process 1 and see the environment at /newroot */
	const char *r = access("/newroot/usr", F_OK) ? "" : "/newroot";
	char path[128];

	if (sound_fd < 0)
		return;
	for (int i = 0; i < 3; i++) {
		snprintf(path, sizeof(path), "%s%s", r, prog[i]);
		if (access(path, X_OK))
			return;
	}
	/* Without systemd /run is on the disk: sockets of an earlier start would
	 * look ready before anyone listens. (systemd's /run is new each time.) */
	if (sysd.state != SYSD_UP && sound_pids[0] <= 0) {
		static const char *const old[] = { "/pipewire-0", "/pipewire-0-manager", "/pulse/native" };
		for (int i = 0; i < 3; i++) {
			snprintf(path, sizeof(path), "%s" SOUND_RUN "%s", r, old[i]);
			unlink(path);
		}
	}
	for (int i = 0; i < 3; i++) {
		if (sound_pids[i] > 0)
			continue;
		pid_t p = systemd_fork();
		if (!p) {
			sigset_t none;
			sigemptyset(&none);
			sigprocmask(SIG_SETMASK, &none, NULL);
			signal(SIGPIPE, SIG_DFL);
			/* systemd's /run is its own: we see it only from inside */
			if (sysd.state == SYSD_UP ? systemd_enter() : *r && (chroot(r) || chdir("/")))
				_exit(127);
			mkdir(SOUND_RUN, 0755);
			if (chdir(SOUND_RUN))	/* its pipe is made here */
				_exit(127);
			setsid();
			umask(0);		/* its sockets are for all */
			int null = open("/dev/null", O_RDWR);
			dup2(null, 0);
			dup2(null, 1);
			dup2(null, 2);
			for (int k = 3; k < 1024; k++)
				close(k);
			char *env[] = { "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
					"HOME=/root", "XDG_RUNTIME_DIR=" SOUND_RUN, "PIPEWIRE_RUNTIME_DIR=" SOUND_RUN, NULL };
			execve(prog[i], (char *[]){ (char *)prog[i], NULL }, env);
			_exit(127);
		}
		sound_pids[i] = p;
		if (p > 0 && ready[i]) {
			snprintf(path, sizeof(path), "/proc/%d/root%s", (int)p, ready[i]);
			wait_for(path);
		}
	}
	if (sound_pids[0] > 0) {
		snprintf(path, sizeof(path), "/proc/%d/root" SOUND_RUN "/pulse", (int)sound_pids[0]);
		chmod(path, 0755);
	}
}

static char **sound_env(char **env, int *ne, const char *user)
{
	int set = 0, root = !*user || !strcmp(user, "0") || !strcmp(user, "root") ||
		!strncmp(user, "0:", 2) || !strncmp(user, "root:", 5);

	if (sound_pids[0] <= 0 || sound_pids[2] <= 0 || (sysd.state == SYSD_UP && !root))
		return env;
	for (int i = 0; i < *ne; i++)
		set |= !strncmp(env[i], "PULSE_SERVER=", 13) || !strncmp(env[i], "PIPEWIRE_RUNTIME_DIR=", 21);
	if (!set) {
		env = push(env, ne, "PULSE_SERVER=unix:" SOUND_RUN "/pulse/native");
		env = push(env, ne, "PIPEWIRE_RUNTIME_DIR=" SOUND_RUN);
	}
	return env;
}

/* A PipeWire's pipe, if it is one not read yet */
static void sound_pipe(const char *path)
{
	struct stat st;
	int free_slot = -1;

	if (stat(path, &st) || !S_ISFIFO(st.st_mode))
		return;
	for (int i = 1; i < MAX_SOUND; i++) {
		if (sounds[i].fd > 0 && sounds[i].dev == st.st_dev && sounds[i].ino == st.st_ino)
			return;
		if (sounds[i].fd <= 0 && free_slot < 0)
			free_slot = i;
	}
	if (free_slot < 0)
		return;
	int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return;
	sounds[free_slot].fd = fd;
	sounds[free_slot].dev = st.st_dev;
	sounds[free_slot].ino = st.st_ino;
}

/* Look for PipeWires' pipes: ours, and with systemd the users' own. Those
 * whose pipe has gone (a user's /run/user went) are let go. */
static void scan_sound(void)
{
	char path[320];

	sound_scanned = now_ms();
	for (int i = 1; i < MAX_SOUND; i++) {
		struct stat st;
		if (sounds[i].fd > 0 && (fstat(sounds[i].fd, &st) || !st.st_nlink)) {
			close(sounds[i].fd);
			sounds[i].fd = 0;
		}
	}
	if (sound_pids[0] > 0) {
		snprintf(path, sizeof(path), "/proc/%d/root" SOUND_RUN "/" SOUND_PIPE, (int)sound_pids[0]);
		sound_pipe(path);
	}
	if (sysd.state != SYSD_UP || sysd.pid <= 0)
		return;
	snprintf(path, sizeof(path), "/proc/%d/root/run/user", (int)sysd.pid);
	DIR *d = opendir(path);
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (e->d_name[0] < '0' || e->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%d/root/run/user/%s/" SOUND_PIPE, (int)sysd.pid, e->d_name);
		sound_pipe(path);
	}
	if (d)
		closedir(d);
}

static void read_sound(void)
{
	static char b[SES_CHUNK];
	ssize_t r;

	while (sound_fd >= 0 && (r = read(sound_fd, b, sizeof(b))) > 0)
		send_frame(0, S_SOUND, 0, b, (uint32_t)r);
	for (int i = 1; i < MAX_SOUND; i++)
		while (sounds[i].fd > 0 && (r = read(sounds[i].fd, b, sizeof(b))) > 0)
			send_frame(0, S_SOUND, (uint32_t)i, b, (uint32_t)r);
}

/* "+PORT" and "-PORT" lines from ports.c, to the keeper */
static void read_ports(int fd)
{
	static char b[4096];
	static size_t n;
	ssize_t r;

	while ((r = read(fd, b + n, sizeof(b) - 1 - n)) > 0) {
		n += (size_t)r;
		b[n] = 0;
		char *line = b, *end;
		while ((end = strchr(line, '\n'))) {
			*end = 0;
			int port = atoi(line + 1);
			if ((*line == '+' || *line == '-') && port > 0 && port < 65536)
				send_frame(0, S_PORT, (uint32_t)port | (*line == '+' ? 1u << 16 : 0), NULL, 0);
			line = end + 1;
		}
		n -= (size_t)(line - b);
		memmove(b, line, n);
	}
}

static void open_session(uint32_t id, uint32_t flags, char *p, uint32_t len)
{
	char **argv = NULL, **env = NULL, *user = "", *cwd = "", *person = NULL;
	int na = 0, ne = 0, slot, rep[2] = { -1, -1 }, hold[2] = { -1, -1 }, theirs[3] = { -1, -1, -1 }, ours[3] = { -1, -1, -1 };
	const char *why = NULL;

	make_sound();
	env = push(env, &ne, NULL);
	ne = 0;
	if (!len || p[len - 1])
		len = 0;
	for (char *s = p; s < p + len; s += strlen(s) + 1) {
		if (*s == 'A')
			argv = push(argv, &na, s + 1);
		else if (*s == 'E')
			env = push(env, &ne, s + 1);
		else if (*s == 'U')
			user = s + 1;
		else if (*s == 'W')
			cwd = s + 1;
		else if (*s == 'P')
			person = s + 1;
	}
	for (slot = 0; slot < MAX_SESSIONS && ses[slot]; slot++)
		;
	if (!na)
		why = "no program given";
	else if (slot == MAX_SESSIONS)
		why = "too many programs at once";

	if (!why && (flags & SES_TTY)) {
		int m = open("/dev/ptmx", O_RDWR | O_NOCTTY | O_CLOEXEC), zero = 0, s = -1;
		if (m >= 0 && !ioctl(m, TIOCSPTLCK, &zero))
			s = ioctl(m, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC);
		if (s < 0)
			why = "cannot open a terminal";
		theirs[0] = theirs[1] = s;
		ours[0] = ours[1] = m;
		if (flags & SES_TTY_ERR)
			theirs[2] = s;
	}
	for (int i = 0; i < 3 && !why; i++) {
		int pp[2];
		if (theirs[i] >= 0)
			continue;
		if (pipe2(pp, O_CLOEXEC)) {
			why = "cannot make a pipe";
			break;
		}
		theirs[i] = pp[i ? 1 : 0];
		ours[i] = pp[i ? 0 : 1];
	}

	if (!why) {
		start_sound();
		scan_sound();
		sound_eager = now_ms() + 15000;
		env = sound_env(env, &ne, user);
	}
	if (!why && (flags & SES_LINKS)) {
		int set = 0;
		make_links();
		for (int i = 0; i < ne; i++)
			set |= !strncmp(env[i], "BROWSER=", 8);
		if (links_fd >= 0 && !set)
			env = push(env, &ne, "BROWSER=" LINKS "/open-on-mac");
	}
	if (!why && (flags & SES_REPORT) && pipe2(rep, O_CLOEXEC))
		why = "cannot make a pipe";
	if (!why && sysd.state == SYSD_UP && !(flags & (SES_OWN | SES_APPS | SES_NO_LOGIN)) &&
	    socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, hold))
		why = "cannot make a socket";
	/* A signal for the new program may come before it has begun: it waits
	 * until become() has undone our own handling of signals. */
	sigset_t all, before;
	sigfillset(&all);
	sigprocmask(SIG_BLOCK, &all, &before);
	pid_t pid = why ? -1 : systemd_fork();
	if (pid)
		sigprocmask(SIG_SETMASK, &before, NULL);
	if (pid == 0) {
		report_fd = rep[1];
		login_hold = hold[1];
		serve_windows = !!(flags & SES_WINDOWS);
		serve_gpu = !!(flags & SES_GPU);
		serve_apps = !!(flags & SES_APPS);
		serve_own = !!(flags & SES_OWN);
		/* theirs[] are all above 2: fds 0-2 are always open here */
		for (int i = 0; i < 3; i++)
			dup2(theirs[i], i);
		if (systemd_enter())
			fprintf(stderr, "linoxs: cannot join systemd: %s\n", strerror(errno));
		if (person) {
			make_person(person);
			person_mac_link(person);
		}
		if (serve_windows)
			x_dir_is_roots();
		/* Without windows (run, shell, ssh) only where Mesa can use it:
		 * the others need not wait for it, nor the Mac have it */
		if (serve_gpu)
			serve_gpu = (serve_windows || has_venus()) && gpu_node();
		become(argv, env, user, cwd);
	}
	if (pid < 0 && !why)
		why = "cannot start a process";
	for (int i = 0; i < 3; i++) {
		int shared = i && theirs[i] == theirs[0];
		if (theirs[i] >= 0 && !shared)
			close(theirs[i]);
	}
	free(argv);
	free(env);
	if (rep[1] >= 0)
		close(rep[1]);
	if (hold[1] >= 0)
		close(hold[1]);
	if (why) {
		if (hold[0] >= 0)
			close(hold[0]);
		char msg[128];
		int n = snprintf(msg, sizeof(msg), "linoxs: %s\n", why);
		for (int i = 0; i < 3; i++)
			if (ours[i] >= 0 && !(i && ours[i] == ours[0]))
				close(ours[i]);
		if (rep[0] >= 0)
			close(rep[0]);
		send_frame(id, S_DATA, 2, msg, (uint32_t)n);
		if (flags & SES_REPORT)
			send_frame(id, S_STARTED, 126, NULL, 0);
		send_frame(id, S_EXIT, 126, NULL, 0);
		return;
	}
	if (sysd.state == SYSD_FAILED && !(flags & (SES_OWN | SES_WINDOWS | SES_APPS))) {
		char msg[512];
		int n = snprintf(msg, sizeof(msg), "linoxs: %s\n", sysd.why);
		send_frame(id, S_DATA, 2, msg, (uint32_t)n);
	}
	struct session *s = calloc(1, sizeof(*s));
	s->id = id;
	s->pid = pid;
	s->tty = !!(flags & SES_TTY);
	s->links = !!(flags & SES_LINKS);
	s->report = rep[0];
	s->hold = hold[0];
	s->credit[1] = s->credit[2] = SES_WINDOW;
	for (int i = 0; i < 3; i++) {
		s->fd[i] = ours[i];
		if (ours[i] >= 0)
			nonblock(ours[i]);
	}
	ses[slot] = s;
	say("session %u: pid %d, %s", id, (int)pid, s->tty ? "terminal" : "pipes");
}

/* Give the program what stdin we hold, and tell the client it was taken. */
static void feed(struct session *s)
{
	while (s->in_len) {
		ssize_t n = s->fd[0] < 0 ? (ssize_t)s->in_len : write(s->fd[0], s->in, s->in_len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return;
		if (n < 0) {		/* it has closed its stdin */
			close_stream(s, 0);
			continue;
		}
		uint32_t used = (uint32_t)n;
		say("%lld session %u: took %zd bytes", now_ms(), s->id, n);
		s->in_len -= (size_t)n;
		memmove(s->in, s->in + n, s->in_len);
		send_frame(s->id, S_WINDOW, 0, &used, sizeof(used));
	}
	if (s->in_eof && !s->tty)
		close_stream(s, 0);
}

/* Send on what the program has written. Returns 1 if there may be more:
 * the client's window is full, or a terminal may still be delivering. */
static int drain(struct session *s, int i)
{
	static char buf[SES_CHUNK];

	while (s->fd[i] >= 0) {
		if (!s->credit[i])
			return 1;
		size_t want = s->credit[i] < sizeof(buf) ? s->credit[i] : sizeof(buf);
		ssize_t n = read(s->fd[i], buf, want);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return s->tty && i == 1;
		if (n <= 0) {		/* EIO: the pty's last user has gone */
			close_stream(s, i);
			break;
		}
		s->credit[i] -= (uint32_t)n;
		say("%lld session %u: %zd bytes from %d", now_ms(), s->id, n, i);
		send_frame(s->id, S_DATA, (uint32_t)i, buf, (uint32_t)n);
	}
	return 0;
}

static void shut_down(uint32_t arg) __attribute__((noreturn));

static void reap(void)
{
	int st;
	pid_t p;

	while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
		sound_ended(p);
		if (p == sysd.pid) {
			int was = sysd.state;

			sysd.pid = 0;
			say("systemd ended, status 0x%x", st);
			if (was == SYSD_STARTING) {
				sysd.state = SYSD_FAILED;
				sysd.why = "systemd ended while it started, so this runs without it; "
					   "the log of the environment may say why";
			} else if (WIFSIGNALED(st) && WTERMSIG(st) == SIGHUP) {
				systemd_start();	/* systemctl reboot */
			} else {
				shut_down(1);		/* poweroff; and it has ended the rest */
			}
			continue;
		}
		for (int i = 0; i < MAX_SESSIONS; i++)
			if (ses[i] && ses[i]->pid == p && !ses[i]->exited) {
				ses[i]->exited = 1;
				ses[i]->exit_ms = now_ms();
				ses[i]->status = WIFEXITED(st) ? WEXITSTATUS(st) :
					128 + WTERMSIG(st);
			}
	}
}

/* The program runs, or could not be run: tell the client. */
static void report(struct session *s)
{
	char c = 0;
	ssize_t n;

	while ((n = read(s->report, &c, 1)) < 0 && errno == EINTR)
		;
	close(s->report);
	s->report = -1;
	send_frame(s->id, S_STARTED, n == 1 ? (uint32_t)(unsigned char)c : 0, NULL, 0);
}

/* End every process and leave the disk clean, then power off. ARG as
 * S_SHUTDOWN's. */
static void shut_down(uint32_t arg)
{
	long long until = now_ms() + (arg ? (arg - 1) * 1000LL : sysd.pid ? SES_SYSTEMD_STOP * 1000LL : 5000);
	struct timespec tick = { 0, 5000000 };
	int killed = 0;

	say("shutting down");
	for (int i = 0; i < MAX_SESSIONS; i++)
		if (ses[i])
			for (int k = 0; k < 3; k++)
				close_stream(ses[i], k);
	if (sysd.pid) {
		if (sysd.notify >= 0)
			close(sysd.notify);	/* see systemd_up */
		/* It ends its services in order, and then all else inside; to
		 * our programs we say it ourselves. */
		kill(sysd.pid, SIGRTMIN + 4);
		if (ports_pid > 0)	/* ours, not systemd's: it waits for nothing */
			kill(ports_pid, SIGTERM);
		for (int i = 0; i < MAX_SESSIONS; i++)
			if (ses[i] && !ses[i]->exited) {
				kill(-ses[i]->pid, SIGTERM);
				kill(-ses[i]->pid, SIGHUP);
				kill(-ses[i]->pid, SIGCONT);
			}
	} else {
		kill(-1, SIGTERM);
		kill(-1, SIGHUP);	/* shells ignore SIGTERM */
		kill(-1, SIGCONT);
	}
	while (1) {
		pid_t p = waitpid(-1, NULL, WNOHANG);
		if (p < 0 && errno == ECHILD)
			break;
		if (p != 0)
			continue;
		if (now_ms() > until) {
			if (killed)
				break;	/* stuck in the kernel */
			killed = 1;
			until += 2000;
			kill(-1, SIGKILL);
		}
		nanosleep(&tick, NULL);
	}
	sync();
	if (mount(NULL, "/", NULL, MS_REMOUNT | MS_RDONLY, NULL))
		fprintf(stderr, "linoxs: the disk could not be unmounted cleanly "
			"(%s); it is checked at the next start\n", strerror(errno));
	finish(0);
	_exit(0);
}

/* To its group; or to itself, if it has not come to make that yet (become):
 * then the signal waits, as they are blocked there. */
static void kill_group(const struct session *s, int sig)
{
	if (kill(-s->pid, sig) && errno == ESRCH)
		kill(s->pid, sig);
}

static void handle(struct ses_frame *f, char *p)
{
	struct session *s = find(f->id);

	if (f->type == S_MIC_DATA) {
		mic_data(p, f->len);
		return;
	}
	say("%lld frame %u: type %u arg %u len %u", now_ms(), f->id, f->type, f->arg, f->len);
	if (f->type == S_SHUTDOWN)
		shut_down(f->arg);
	if (f->type == S_OPEN) {
		open_session(f->id, f->arg, p, f->len);
		return;
	}
	if (!s)
		return;		/* it has exited; the client will hear */
	switch (f->type) {
	case S_DATA:
		if (s->in_len + f->len > SES_WINDOW)
			return;		/* not from our client */
		if (!s->in)
			s->in = malloc(SES_WINDOW);
		memcpy(s->in + s->in_len, p, f->len);
		s->in_len += f->len;
		feed(s);
		break;
	case S_EOF:
		s->in_eof = 1;
		feed(s);
		break;
	case S_WINDOW:
		if ((f->arg == 1 || f->arg == 2) && f->len == sizeof(uint32_t)) {
			uint32_t n;
			memcpy(&n, p, sizeof(n));
			s->credit[f->arg] += n;
		}
		break;
	case S_SIGNAL:
		if (s->exited || (f->arg & 0xff) < 1 || (f->arg & 0xff) > 64)
			break;
		if (f->arg & SES_ONE)
			kill(s->pid, (int)(f->arg & 0xff));
		else
			kill_group(s, (int)(f->arg & 0xff));
		break;
	case S_SIZE: {
		struct winsize w = { .ws_row = f->arg >> 16, .ws_col = f->arg & 0xffff };
		if (s->tty && s->fd[1] >= 0)
			ioctl(s->fd[1], TIOCSWINSZ, &w);
		break;
	}
	case S_CLOSE:		/* as when a terminal window is closed */
		if (!s->exited)
			kill_group(s, SIGHUP);
		for (int i = 0; i < 3; i++)
			close_stream(s, i);
		break;
	}
}

static void on_child(int sig)
{
	(void)sig;
}

void serve_sessions(void)
{
	static char *buf;
	static struct pollfd pf[6 + MAX_SOUND + 4 * MAX_SESSIONS];	/* stdin, systemd, links, sound, microphone, ports */
	size_t len = 0, cap = sizeof(struct ses_frame) + SES_MAX;
	struct sigaction sa = { .sa_handler = on_child };
	sigset_t block, open_mask;

	buf = malloc(cap);
	nonblock(0);		/* whatever poll says, never sleep in a read */
	signal(SIGPIPE, SIG_IGN);
	sigaction(SIGCHLD, &sa, NULL);
	sigemptyset(&block);
	sigaddset(&block, SIGCHLD);
	sigprocmask(SIG_BLOCK, &block, &open_mask);
	sigdelset(&open_mask, SIGCHLD);
	if (getenv("LINOXS_INIT"))
		systemd_start();
	int told = 0;
	/* An environment's ports, for the Mac's localhost (the keeper asks) */
	int ports_fd = getenv("LINOXS_PORTS") ? ports_start() : -1;

	while (1) {
		int n = 1, wait_ms = -1;

		if (sysd.state == SYSD_STARTING) {
			wait_ms = sysd.until > now_ms() ? (int)(sysd.until - now_ms()) : 0;
			if (!wait_ms) {		/* it goes on starting; we do not wait */
				fprintf(stderr, "linoxs: systemd has not finished starting after a minute\n");
				systemd_up();
				wait_ms = -1;
			}
		}
		if (!told && sysd.state != SYSD_STARTING) {
			told = 1;
			make_sound();
			send_frame(0, S_READY, 0, NULL, 0);
		}

		pf[0] = (struct pollfd){ .fd = len < cap ? 0 : -1, .events = POLLIN };
		for (int i = 0; i < MAX_SESSIONS; i++) {
			struct session *s = ses[i];
			if (!s)
				continue;
			if (s->exited && wait_ms < 0)
				wait_ms = 20;
			if (s->report >= 0)
				pf[n++] = (struct pollfd){ .fd = s->report, .events = POLLIN };
			if (s->fd[0] >= 0 && s->in_len)
				pf[n++] = (struct pollfd){ .fd = s->fd[0], .events = POLLOUT };
			for (int k = 1; k < 3; k++)
				if (s->fd[k] >= 0 && s->credit[k])
					pf[n++] = (struct pollfd){ .fd = s->fd[k], .events = POLLIN };
		}
		if (sysd.state == SYSD_STARTING)
			pf[n++] = (struct pollfd){ .fd = sysd.notify, .events = POLLIN };
		if (links_fd >= 0)
			pf[n++] = (struct pollfd){ .fd = links_fd, .events = POLLIN };
		if (sound_fd >= 0)
			pf[n++] = (struct pollfd){ .fd = sound_fd, .events = POLLIN };
		for (int i = 1; i < MAX_SOUND; i++)
			if (sounds[i].fd > 0)
				pf[n++] = (struct pollfd){ .fd = sounds[i].fd, .events = POLLIN };
		/* While programs run, a new PipeWire may start: look every 2 s, and
		 * soon after a session begins every 100 ms. A user's own starts
		 * when a program first plays, and its pipe holds only ~170 ms. */
		int any = 0;
		for (int i = 0; i < MAX_SESSIONS && !any; i++)
			any = ses[i] != NULL;
		if (any && sound_fd >= 0) {
			long long every = now_ms() < sound_eager ? 100 : 2000;
			long long due = sound_scanned + every - now_ms();
			if (due <= 0) {
				scan_sound();
				due = every;
			}
			if (wait_ms < 0 || wait_ms > due)
				wait_ms = (int)due;
		}
		if (ports_fd >= 0)
			pf[n++] = (struct pollfd){ .fd = ports_fd, .events = POLLIN };
		if (mic_fd >= 0 && !mic_on)	/* room in it: recording begins */
			pf[n++] = (struct pollfd){ .fd = mic_fd, .events = POLLOUT };
		if (mic_on && (wait_ms < 0 || wait_ms > 250))	/* has it ended? */
			wait_ms = 250;
		struct timespec t = { wait_ms / 1000, (wait_ms % 1000) * 1000000L };
		if (ppoll(pf, (nfds_t)n, wait_ms < 0 ? NULL : &t, &open_mask) < 0 && errno != EINTR)
			shut_down(0);
		if (sysd.state == SYSD_STARTING)
			systemd_news();

		if (pf[0].revents) {
			ssize_t r = read(0, buf + len, cap - len);
			if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN))
				shut_down(0);	/* the keeper has gone */
			if (r > 0)
				len += (size_t)r;
		}
		if (len) {	/* also what waited for systemd */
			size_t at = 0;
			struct ses_frame f;
			while (len - at >= sizeof(f)) {
				memcpy(&f, buf + at, sizeof(f));
				if (f.len > SES_MAX)
					shut_down(0);
				if (len - at < sizeof(f) + f.len)
					break;
				if (sysd.state != SYSD_STARTING)
					handle(&f, buf + at + sizeof(f));
				else if (f.type == S_SHUTDOWN)
					shut_down(f.arg);
				at += sizeof(f) + f.len;
			}
			if (sysd.state != SYSD_STARTING) {
				len -= at;
				memmove(buf, buf + at, len);
			}
		}
		pf[0].revents = 0;
		reap();
		if (links_fd >= 0)	/* now: before a client hears of an end */
			read_links();
		read_sound();
		if (ports_fd >= 0)
			read_ports(ports_fd);
		mic_check();
		for (int i = 0; i < MAX_SESSIONS; i++) {
			struct session *s = ses[i];
			if (!s)
				continue;
			int gone = s->exited;	/* seen before the last read */
			if (s->report >= 0) {
				struct pollfd r = { .fd = s->report, .events = POLLIN };
				if (poll(&r, 1, 0) > 0)
					report(s);
			}
			feed(s);
			int more = drain(s, 1) | drain(s, 2);
			if (!gone)
				continue;
			/* A terminal's last output may still be on its way; it
			 * ends with EIO, unless another process holds on to it. */
			int full = (s->fd[1] >= 0 && !s->credit[1]) || (s->fd[2] >= 0 && !s->credit[2]);
			if (more && (full || now_ms() - s->exit_ms < 200))
				continue;
			uint64_t stamp = programs_stamp();
			send_frame(s->id, S_EXIT, (uint32_t)s->status, &stamp, sizeof(stamp));
			for (int k = 0; k < 3; k++)
				close_stream(s, k);
			if (s->hold >= 0)
				close(s->hold);
			free(s->in);
			free(s);
			ses[i] = NULL;
		}
	}
}

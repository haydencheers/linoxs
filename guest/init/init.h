/* SPDX-License-Identifier: GPL-2.0 */
#ifndef LINOXS_INIT_H
#define LINOXS_INIT_H

#include <stdint.h>
#include <sys/types.h>

void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* In a forked child whose fds 0-2 are set up: become the program. CWD ""
 * means the user's home directory, NULL means stay. */
extern int report_fd;
void become(char **argv, char **env, const char *user, const char *cwd)
	__attribute__((noreturn));

/* own.c: cp and top, run by init itself */
extern int serve_own;
void own_program(char **argv) __attribute__((noreturn));

/* gpu.c */
int gpu_node(void);
uint64_t gpu_number(void);
char **browser_words(char **argv);
int has_venus(void);

/* windows.c */
void make_person(const char *spec);	/* person.c: NAME:UID */
void person_mac_link(const char *spec);	/* person.c: ~/Mac, with --mac-files */
extern int serve_windows, serve_gpu, serve_apps;
char **start_windows(char **env, char ***argv, int bus);
void list_apps(char **env) __attribute__((noreturn));
uint64_t programs_stamp(void);
int in_path(const char *prog, char **env);

/* Power off; STATUS becomes linoxs-vm's exit status. */
void finish(int status) __attribute__((noreturn));

/* sessions.c: serve programs until told to stop. */
void serve_sessions(void) __attribute__((noreturn));

void say(const char *fmt, ...);
void die(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void must_mount(const char *src, const char *dst, const char *type,
		unsigned long flags, const char *data);
void mount_disk(const char *dev, const char *at);	/* volume.c */

char **decode_list(const char *s);

/* settings.c: docker run's --ulimit, --sysctl and others */
const char *setting(const char *name);
void resolv_conf(char *out, size_t size);
void machine_settings(void);
const char *program_settings(gid_t *groups, int *ngroups, int max);

/* systemd.c */
struct sysd {
	enum { SYSD_NONE, SYSD_STARTING, SYSD_UP, SYSD_FAILED } state;
	pid_t pid;
	int notify;		/* to be polled while it starts */
	long long until;	/* sysd_now() when we wait no longer */
	const char *why;	/* SYSD_FAILED */
};
extern struct sysd sysd;
void systemd_start(void);
void systemd_news(void);
void systemd_up(void);
pid_t systemd_fork(void);
int systemd_enter(void);
long long sysd_now(void);	/* sessions.c */

/* login.c */
struct msg { unsigned char b[1024]; size_t n; };	/* D-Bus */
void m_pad(struct msg *m, size_t to);
void m_u32(struct msg *m, uint32_t v);
void m_str(struct msg *m, const char *s);
void m_field(struct msg *m, char code, char type, const char *s);
extern int login_hold;		/* to process 1 */
extern int logged_in;
char **login(char **env, uid_t uid, const char *kind);

/* volume.c */
void mount_volume(const char *dev, const char *dst, int ro, int nocopy);
void volumes_down(void);

void x_dir_is_roots(void);	/* windows.c */

/* ports.c: watches TCP ports for the Mac's localhost; its pipe */
int ports_start(void);
extern pid_t ports_pid;	/* its process, or 0 */

#endif

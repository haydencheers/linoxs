/* SPDX-License-Identifier: GPL-2.0 */
/* What env.c (environments, their keeper) and container.c (docker's words
 * for them) share. */
#ifndef LINOXS_ENV_H
#define LINOXS_ENV_H

#include <stdint.h>

#include "cli.h"
#include "../guest/init/session.h"

struct js;

char *file_of(const char *name, const char *file);
char *dir_of(const char *name);
void need(const char *name);
long long now_ms(void);
long long wall_ms(void);
int lock(const char *name, int wait_ms);
void put_frame(struct buf *b, uint32_t id, uint32_t type, uint32_t arg, const void *p, size_t len);
void send_all(int s, struct buf *b);
uint32_t gpu_flag(void);
int reach(const char *name, const struct opts *o, int *started);
int served(const char *name);		/* a connection to its keeper, or -1 */
/* From when a container exists until someone looks after it, ^C waits. */
void hold_signals(int on);
void saved_options(const char *name, struct opts *o);
char *person_here(void);
void build_request(const char *name, const struct opts *o, int tty, int argc, char **argv, struct buf *req);
int attend(int s, const struct buf *request, uint32_t type, uint32_t flags, int input);
void sweep(void);
int receive_fd(int s, int flags);
void pass_fd(int s, int fd);
void remove_env(const char *name);	/* we hold its lock, or are its keeper */
void env_make(const char *name, struct opts *o, int container, const struct list *entrypoint,
	      const struct list *cmd);
void env_start_keep(const char *name, int nopts, char **optv);
/* apps.c: the Mac apps of linoxs apps */
extern uint64_t programs_stamp;
void apps_follow(const char *name);		/* after a session */
void apps_renamed(const char *old, const char *name);
void apps_removed(const char *dir);
int env_stop_one(const char *name, uint32_t grace, struct ses_stop how);

/* container.c, for cp.c and inspect.c */
struct word_opt {		/* an option of docker's words */
	const char *name;
	char letter;
	int *flag;		/* without a value */
	const char **val;
	struct list *list;
};
struct list word_options(int argc, char **argv, const struct word_opt *t, const char *use);
const char *mac_home(void);	/* the Mac user's home folder */
const char *find_con(const char *w);	/* by name or ID, or NULL */
const char *must_find(const char *w);
int watch_end(const char *name);
void wait_end(int l);
void ports_of(const char *name, struct list *guest, struct list *host);
int container_cp(int argc, char **argv);	/* cp.c */
int container_top(int argc, char **argv);
int container_share(int argc, char **argv);
int own_run(const char *name, int argc, char **argv, int input, int start);
int container_stats(int argc, char **argv);	/* stats.c */
void env_names(struct list *l);
int env_info(const char *name, struct ses_info *inf);	/* 0: it does not run */
/* docker's FORMAT: HEADS are {field, heading}; OF NULL: the headings */
char *fill_in(const char *format, const char *const (*heads)[2],
	      const char *(*value)(const void *of, size_t field, int full), const void *of, int full);
void columns(const struct list *lines);
/* images.c */
struct image { const char *ref, *id; long long size; int used, amd64; };
/* Every name in the store, what it is, and whether a container was made of it */
struct image *images(int *n);
int image_helper(const char *word, const struct list *names, int quiet);
const char *span(long long ms);			/* container.c: "5 minutes" */
/* inspect.c: by name or ID; TAGS, if not NULL: all its names */
const char *image_id(const char *w, struct list *tags);
int image_is(const char *ref, const char *w);	/* is W a way to write REF? */
const char *image_full(const char *w);		/* docker.io/library/alpine:latest */
int container_export(int argc, char **argv);	/* cp.c */
int container_diff(int argc, char **argv);
/* upkeep.c */
int is_paused(const char *name);
int container_pause(int argc, char **argv);
int container_unpause(int argc, char **argv);
int container_update(int argc, char **argv);
const char *room_text(long long n);
long long containers_pruned(void);		/* container.c; bytes */
/* inside.c: linoxs ps --in NAME */
int containers_in(const char *name, int all, int quiet, const char *format);
/* health.c */
void health_resumed(void);
void health_make(const char *dir, const char *image_id, const struct opts *o);
struct js *health_config(const char *name);
struct js *health_state(const char *name);
const char *health_word(const char *name);
void health_load(const char *name, const struct opts *o);
void health_started(void);
void health_ended(void);
int health_wait(int ms);
int health_running(void);
int health_turn(struct buf *out, uint32_t *next_id);
void health_frame(const struct ses_frame *f, const char *p);
/* inspect.c */
struct js *image_config(const char *id);	/* its sha256 */
long long health_duration(const char *s);	/* "1m30s" in ns; -1: not one */
/* A file of the store's refs: the image's ID, or NULL; *REF: its name */
const char *image_named(const char *file, const char **ref);
const char *env_image(const char *name);	/* the ID of what it was made of */
char *read_file(const char *path);		/* or NULL */
void time_text(long long ms, char s[64]);
int inspect(int argc, char **argv);		/* inspect.c */

/* A container's state: zero for what has not happened yet. */
struct state {
	long long started, finished;	/* ms since 1970 */
	int status;
};
struct state get_state(const char *name);
int is_up(const char *name);		/* does something hold its lock? */

/* The output file: after each of these, LEN bytes */
void log_config(const struct opts *o, int *none, long long *max, int *files);
struct out_head {
	int64_t ms;
	uint32_t stream, len;
};

int default_browser(char *path, size_t n);

#endif

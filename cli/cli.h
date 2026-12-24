/* SPDX-License-Identifier: GPL-2.0 */
/* What linoxs.c (options, one-off runs) and env.c (environments) share. */
#ifndef LINOXS_CLI_H
#define LINOXS_CLI_H

#include <stddef.h>

struct buf {
	char *s;
	size_t len, cap;
};

struct list {
	const char **v;
	int n;
};

/* The options of run and create; a later one replaces or adds to an earlier. */
struct opts {
	struct list vols, env, env_files, ports, hosts;
	struct list set;	/* NAME=VALUE for init (settings.c) */
	const char *mem, *cpus, *root, *workdir, *user, *entrypoint, *image, *disk, *size, *hostname;
	const char *name, *cidfile, *stop_signal, *stop_timeout;
	int no_cwd, debug, no_net, rm, detach, interactive, tty;
	int desktop;		/* for gui: the environment's ordinary user */
	int with_person;	/* for ssh: make that user, if not there */
	int only_own;		/* cp: started for init's own programs, not for others */
	struct list labels;
	struct list expose;
	struct list label_files, vols_from;
	const char *cpu_quota, *cpu_period;
	int publish_all;	/* -P */
	struct list health;	/* NAME=VALUE (health.c) */
	int systemd;		/* --init systemd (decision 0016) */
	int mac_files;		/* --mac-files 1, --no-mac-files -1 (decision 0024) */
	const char *ip;		/* --ip: its address on its one --network */
	struct list links;	/* --link NAME[:ALIAS], through a shared network */
	const char *mac_address;	/* --mac-address: eth0's */
	const char *platform;	/* --platform linux/amd64: the image's (decision 0022) */
	const char *emulate;	/* amd64: the machine runs x86-64 programs under QEMU */
	const char *log_driver;	/* --log-driver json-file, local or none */
	struct list log_opts;	/* --log-opt max-size=, max-file= */
	int attach;		/* --attach: bits 1 stdin, 2 stdout, 4 stderr; 0: as usual */
	const char *restart;	/* --restart (restart.c) */
	struct list networks;	/* --network NAME (network.c) */
	struct list net_aliases;	/* --network-alias */
};
extern int attach_mask;		/* env.c: which streams attend() shows (--attach) */

extern int fail_status;		/* what fail() exits with: 125 */
void fail(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));
void put(struct buf *b, const void *s, size_t n);
void puts_(struct buf *b, const char *s);
void add(struct list *l, const char *s);
void put_list(struct buf *b, const char *name, const struct list *l);
char *absolute(const char *path);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void env_set(struct list *l, const char *kv, const char *what);
void env_file(struct list *l, const char *path);
char *read_line(const char *path);
void read_args(const char *path, struct list *l);
const char *exe_dir(void);
char *image_dir(const char *image, const char *platform);
const char *image_arch(const char *dir);	/* arm64 or amd64 */
void image_platform(struct opts *o, const char *dir);	/* amd64: o->emulate, docker's warning */
extern const char *detach_with;	/* --detach-keys (env.c) */
void sound_play(unsigned stream, const char *p, size_t n);	/* sound.c */
void sound_mic(int on);
int sound_mic_fd(void);
void settle_options(struct opts *o);		/* env.c */
void check_detach_keys(const char *keys);
const char *cpus_of(const char *quota, const char *period);	/* docker's older way */
void ports_of_image(struct opts *o, const char *dir);	/* -P: into O's ports */

/* Parse options from V; returns the index of the first other word. */
int parse(struct opts *o, int argc, char **argv);
/* Check -v options and make their host paths absolute. */
void volumes(const struct list *vols, struct list *out);
/* Listen for -p's TCP ports; UDP gets one specification for each UDP port. */
#define MAX_TCP_PORTS 128	/* as os-linoxs/hostport.c */
struct port { int fd, guest; };
void publish(const struct list *specs, struct list *udp, struct port *tcp, int *ntcp);
extern const char *ports_file;
void usage(void);
/* The start of every kernel command line: memory and initramfs. */
void kernel_words(struct buf *cmd, const char *mem, const char *cpus, const char *emulate);
/* Start the network helper, then become linoxs-vm. KEEPER: our fds 0 and 1
 * are a keeper's channel, which the helper must not hold. */
void boot(struct buf *cmd, const struct opts *o, int keeper) __attribute__((noreturn));

/* settings.c */
void setting(struct opts *o, const char *name, const char *value);
void put_settings(struct buf *cmd, const struct opts *o);

void image_ports(const char *id, struct list *l);	/* inspect.c */

/* health.c */
void health_option(struct opts *o, const char *name, const char *value);
void health_options_ok(const struct opts *o);	/* or fail */

/* env.c */
int env_exists(const char *name);
int env_run(const char *name, const struct opts *given, int nopts, char **optv,
	    int argc, char **argv);
int env_create(int argc, char **argv);
int env_new(int argc, char **argv);
int env_run_cmd(int argc, char **argv);	/* linoxs.c */
int environment_cmd(int argc, char **argv);
int env_shell(int argc, char **argv);
int env_gui(int argc, char **argv);
void desktop_refresh(const char *name);
int env_apps(int argc, char **argv);	/* apps.c */
int env_ssh(int argc, char **argv);	/* ssh.c */
int env_up(int argc, char **argv);	/* project.c */
/* ready.c: IMG is the image's directory */
int ready_clone(const char *img, const char *disk);
void ready_keep(const char *img, const char *disk);
void ready_own(const char *img, const char *disk);
int is_container(const char *name);
int env_ls(int argc, char **argv);
int env_copy(int argc, char **argv);	/* backup.c */
int env_backup(int argc, char **argv);
int env_restore(int argc, char **argv);
extern const char *const env_files[];
char *env_new_dir(void);
void env_named(char *dir, const char *name);
void env_free_name(const char *name);	/* or fail */
int nearly_full(char **left);		/* the Mac's disk; LEFT: how much there is */
int env_lock(const char *name);
void grow_disk(const char *disk, const char *what, const char *size);
void env_grow(const char *name, const char *size);	/* update --size */
const char *home(void);		/* LINOXS_HOME or ~/.linoxs */
int good_name(const char *name);
const char *size_text(long long n);
long long own_bytes(const char *path);
long long mem_bytes(const char *s);		/* inspect.c: "2G", as -m takes it; NULL: 0 */
long long size_option(const char *s, long long min);	/* "100G" */
long long log_size(const char *s);	/* --log-opt max-size: "10m" */
/* Run linoxs-unpack MODE in a guest on the disk file DISK. */
void prepare_disk(const char *mode, const char *disk);
/* The environments whose saved options name this volume: "a, b", or "" */
const char *volume_users(const char *volume);

void osc52_scan(const char *p, size_t n);	/* osc52.c: a terminal program copies */

/* restart.c: --restart, and starting at login */
enum { RESTART_NO, RESTART_ON_FAILURE, RESTART_ALWAYS, RESTART_UNLESS_STOPPED };
int restart_policy(const char *v, int *max);	/* or fail */
const char *restart_name(int policy);
int restart_count(const char *name);
int restart_waiting(const char *name);
void stopped_by_hand(const char *name, int on);
void restart_after(const char *name, int container, int status, long long ran, int asked);
int autostart(int argc, char **argv);

/* container.c: docker's words (decision 0012) */
int signal_number(const char *s);	/* Linux's; or fail */
int stop_seconds(const char *s);	/* -1: no limit; or fail */
int container_run(struct opts *o, int argc, char **argv);
int container_create(struct opts *o, int argc, char **argv);
extern const char *inspect_type;	/* inspect.c: what `linoxs volume inspect` says */
int docker_word(int argc, char **argv);	/* -1: not one of them */
extern int env_words;	/* after `linoxs environment`: names are environments' */
const char *find_any(const char *w);	/* of either kind; NULL: none */

/* images.c */
int images_cmd(int argc, char **argv);
int image_history(int argc, char **argv);
int image_rm(int argc, char **argv);
int image_pull(int argc, char **argv);
/* upkeep.c */
int cpu_count(const char *s);			/* linoxs.c */
int image_prune(int argc, char **argv);
int volume_prune(int argc, char **argv);
int system_cmd(int argc, char **argv);
int version(int argc, char **argv);
int info_cmd(int argc, char **argv);	/* upkeep.c */
char *find_file(const char *env, const char *rel);	/* linoxs.c */

/* volume.c */
void volume_names(struct list *names);
long long volume_room(const char *name);
int volume_free(const char *name);		/* does nobody use it now? */
int volume_remove(const char *name);
struct locks { int fd[16], n; };
int is_named(const char *vol);
void volume_make(const char *name, const char *size);
void attach_volumes(struct list *vols, struct buf *cmd, struct locks *locks);
int volume_cmd(int argc, char **argv);
/* network.c: user-defined networks */
int network_cmd(int argc, char **argv);
int compose_cmd(int argc, char **argv);	/* compose.c */
int build_cmd(int argc, char **argv);	/* build.c */
int net_exists(const char *net);
const char *net_address(const char *net, const char *name);
const char *net_join(const char *net, const char *name, const struct list *aliases, const char *ip);
void net_links(const struct opts *o, struct list *hosts);
void net_forget(const char *name);
void net_renamed(const char *name, const char *to);
void net_start_words(const char *name, const struct opts *o, struct buf *cmd);
void net_check(const struct opts *o);

#endif

/* SPDX-License-Identifier: GPL-2.0 */
/* Compose files in one machine (plan R.8, decision 0021) */
#ifndef LINOXS_COMPOSE_H
#define LINOXS_COMPOSE_H

#include "cli.h"

#define MAX_SERVICES 32

struct service {
	const char *name, *image, *workdir, *user, *restart, *hostname, *stop_signal;
	struct list command, entrypoint;	/* has_*: given, even empty */
	int has_command, has_entrypoint, tty;
	struct list env, env_files, ports, volumes, tmpfs, depends, hosts, aliases, profiles;
};

struct project {
	const char *name, *dir;
	struct service s[MAX_SERVICES];
	int n;
	struct list volumes, external;	/* top-level named volumes; external ones */
};

void compose_read(struct project *p, const char *dir, const char *file);	/* or fail */
int compose_run(struct project *p, int argc, char **argv);	/* compose-run.c */

#endif

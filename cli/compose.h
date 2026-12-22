/* SPDX-License-Identifier: GPL-2.0 */
/* Compose files in one machine (plan R.8, decision 0021) */
#ifndef LINOXS_COMPOSE_H
#define LINOXS_COMPOSE_H

#include "cli.h"

#define MAX_SERVICES 32

struct service {
	const char *name, *image, *workdir, *user, *restart, *hostname, *stop_signal;
	const char *platform;		/* linux/amd64: under QEMU (decision 0022) */
	/* build: (decision 0026): its context, Dockerfile, target, args as NAME=VALUE */
	const char *build_ctx, *build_file, *build_target;
	struct list build_args;
	int has_build;
	struct list command, entrypoint;	/* has_*: given, even empty */
	int has_command, has_entrypoint, tty, init;
	long long stop_grace;		/* stop_grace_period in ns, -1 if not given */
	struct list env, env_files, ports, volumes, tmpfs, depends, hosts, aliases, profiles;
	struct list conditions;		/* depends_on's, one for each of depends */
	/* healthcheck: test as docker's Test (CMD, CMD-SHELL, NONE); times in
	 * ns, -1 if not given; retries 0 if not */
	struct list health_test;
	long long h_interval, h_timeout, h_start, h_start_interval;
	int has_health, h_retries;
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

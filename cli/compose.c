// SPDX-License-Identifier: GPL-2.0
/*
 * linoxs compose: a Compose project in one machine (plan R.8, decision 0021).
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cli.h"
#include "compose.h"
#include "env.h"

static void show_list(const char *what, const struct list *l)
{
	if (!l->n)
		return;
	printf("    %s:\n", what);
	for (int i = 0; i < l->n; i++)
		printf("      - %s\n", l->v[i]);
}

/* config: what was read, as linoxs understands it */
static int config(struct project *p)
{
	printf("name: %s\nservices:\n", p->name);
	for (int i = 0; i < p->n; i++) {
		struct service *s = &p->s[i];
		printf("  %s:\n    image: %s\n", s->name, s->image);
		if (s->has_build) {
			printf("    build:\n      context: %s\n", s->build_ctx);
			if (s->build_file)
				printf("      dockerfile: %s\n", s->build_file);
			if (s->build_target)
				printf("      target: %s\n", s->build_target);
			show_list("  args", &s->build_args);
		}
		if (s->has_entrypoint)
			show_list("entrypoint", &s->entrypoint);
		if (s->has_command)
			show_list("command", &s->command);
		show_list("environment", &s->env);
		show_list("env_file", &s->env_files);
		show_list("ports", &s->ports);
		show_list("volumes", &s->volumes);
		show_list("tmpfs", &s->tmpfs);
		if (s->depends.n) {
			printf("    depends_on:\n");
			for (int k = 0; k < s->depends.n; k++)
				printf("      %s: %s\n", s->depends.v[k], k < s->conditions.n ? s->conditions.v[k] : "service_started");
		}
		show_list("healthcheck.test", &s->health_test);
		show_list("extra_hosts", &s->hosts);
		show_list("aliases", &s->aliases);
		if (s->workdir)
			printf("    working_dir: %s\n", s->workdir);
		if (s->user)
			printf("    user: %s\n", s->user);
		if (s->restart)
			printf("    restart: %s\n", s->restart);
	}
	show_list("volumes", &p->volumes);
	return 0;
}

/* linoxs compose ls: the compose projects (stacks), each backed by a machine
 * named compose-NAME. Its own command, not docker-identical (decision 0028);
 * the containers in a stack are linoxs compose ps. */
static int compose_ls(void)
{
	struct list names = { 0 };
	int any = 0;

	env_names(&names);
	for (int i = 0; i < names.n; i++) {
		const char *n = names.v[i];
		if (strncmp(n, "compose-", 8))
			continue;
		if (!any++)
			printf("%-28s %s\n", "NAME", "STATUS");
		printf("%-28s %s\n", n + 8, is_up(n) ? "running" : "stopped");
	}
	if (!any)
		fprintf(stderr, "linoxs: no compose projects (linoxs compose up starts one)\n");
	return 0;
}

int compose_cmd(int argc, char **argv)
{
	const char *file = NULL, *name = NULL, *dir = NULL;
	int i = 0;

	fail_status = 1;
	if (argc == 1 && (!strcmp(argv[0], "ls") || !strcmp(argv[0], "list")))
		return compose_ls();
	for (; i < argc && argv[i][0] == '-'; i++) {
		if ((!strcmp(argv[i], "-f") || !strcmp(argv[i], "--file")) && i + 1 < argc)
			file = argv[++i];
		else if ((!strcmp(argv[i], "-p") || !strcmp(argv[i], "--project-name")) && i + 1 < argc)
			name = argv[++i];
		else if (!strcmp(argv[i], "--project-directory") && i + 1 < argc)
			dir = argv[++i];
		else
			fail("compose: %s: not an option here", argv[i]);
	}
	if (i == argc)
		fail("usage: linoxs compose ls | [-f FILE] [-p NAME] up [-d] | down [-v] | ps | logs [-f] [SERVICE] |\n"
		     "       exec SERVICE PROGRAM [ARGS...] | stop | start | restart | config");
	struct project p = { 0 };
	if (!dir)
		dir = file && strchr(file, '/') ? strndup(file, (size_t)(strrchr(file, '/') - file)) : ".";
	dir = absolute(dir);
	compose_read(&p, dir, file);
	if (name)
		p.name = name;
	if (!p.name) {		/* the folder's name, as compose: lower case, [a-z0-9_-] */
		const char *b = strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir;
		char *n = strdup(b), *o = n;
		for (const char *c = b; *c; c++)
			if ((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-')
				*o++ = *c;
			else if (*c >= 'A' && *c <= 'Z')
				*o++ = (char)(*c - 'A' + 'a');
		*o = 0;
		p.name = n;
	}
	for (int k = 0; k < p.n; k++)	/* what it builds is called PROJECT-SERVICE, as compose */
		if (p.s[k].has_build && !p.s[k].image)
			p.s[k].image = xasprintf("%s-%s", p.name, p.s[k].name);
	const char *w = argv[i];
	if (!strcmp(w, "config"))
		return config(&p);
	return compose_run(&p, argc - i, argv + i);
}

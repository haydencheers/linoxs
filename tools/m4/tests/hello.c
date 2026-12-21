// SPDX-License-Identifier: GPL-2.0
/* Exit-code, argv, env, stdio and cwd check for `linoxs run`. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int main(int argc, char **argv)
{
	char cwd[4096];
	printf("hello from Linux: argc=%d", argc);
	for (int i = 1; i < argc; i++)
		printf(" [%s]", argv[i]);
	printf("\ncwd=%s\n", getcwd(cwd, sizeof(cwd)) ? cwd : "?");
	if (getenv("GREETING"))
		printf("GREETING=%s\n", getenv("GREETING"));
	fprintf(stderr, "this line is on stderr\n");
	return argc > 1 && !strcmp(argv[1], "fail") ? 3 : 0;
}

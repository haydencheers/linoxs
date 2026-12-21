// SPDX-License-Identifier: GPL-2.0
/*
 * sysret: argument and return passing. Unknown syscalls return -ENOSYS;
 * getppid returns the host's constant; write returns the byte count; argv
 * reaches the program.
 */
#include "rt.h"

int cmain(long *sp)
{
	int fails = 0;
	long argc = sp[0];
	char **argv = (char **)(sp + 1);
	if (sys0(4000) != -ENOSYS) fails++;
	if (sys0(1023) != -ENOSYS) fails++;
	if (sys0(SYS_getppid) != 1) fails++;
	if (sys3(SYS_write, 1, "sysret: ", 8) != 8) fails++;
	puts_("argc ");
	putu((unsigned long)argc);
	for (long i = 0; i < argc; i++) {
		puts_(" [");
		puts_(argv[i]);
		puts_("]");
	}
	puts_(fails ? " FAIL\n" : " ok\n");
	return fails;
}

// SPDX-License-Identifier: GPL-2.0
/* Tiny harness shared by the M3 tests: CHECK prints PASS/FAIL lines, and
 * main returns the failure count as the exit status. */
#include <stdio.h>
#include <stdlib.h>
static int failures;
#define CHECK(cond, ...) do {						\
	int ok_ = (cond);	/* once: cond may have side effects */	\
	printf("%s  ", ok_ ? "PASS" : "FAIL");				\
	if (!ok_) failures++;						\
	printf(__VA_ARGS__);						\
	printf("\n");							\
	fflush(stdout);							\
} while (0)
#define DONE() return failures

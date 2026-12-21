// SPDX-License-Identifier: GPL-2.0
/* The generated contract links: every downcall slot is filled (by a real
 * implementation or its weak stub) and the version matches. */
#include <linoxs/hostabi.h>
#include <stdio.h>

extern const struct linoxs_downcalls linoxs_downcalls;

int main(void)
{
	void *const *slot = (void *const *)&linoxs_downcalls;
	unsigned long n = sizeof(linoxs_downcalls) / sizeof(void *), empty = 0;
	for (unsigned long i = 1; i < n; i++)
		if (!slot[i])
			empty++;
	int ok = linoxs_downcalls.version == LINOXS_HOSTABI_VERSION && empty == 0;
	printf("%s contract: %lu downcall slots, %lu empty\n", ok ? "PASS" : "FAIL", n - 1, empty);
	return !ok;
}

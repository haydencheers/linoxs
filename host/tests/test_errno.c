// SPDX-License-Identifier: GPL-2.0
/* Darwin errno values reach the kernel as Linux values. */
#include <errno.h>
#include <linoxs/os_host.h>
#include <stdio.h>

static int fails;
static void expect(const char *name, int darwin, int linux_val)
{
	int got = linoxs_errno(darwin);
	printf("%s errno %s: darwin %d -> linux %d (want %d)\n",
	       got == linux_val ? "PASS" : "FAIL", name, darwin, got, linux_val);
	fails += got != linux_val;
}

int main(void)
{
	expect("EPERM", EPERM, 1);
	expect("ENOENT", ENOENT, 2);
	expect("EAGAIN", EAGAIN, 11);
	expect("EWOULDBLOCK", EWOULDBLOCK, 11);
	expect("EINPROGRESS", EINPROGRESS, 115);
	expect("ENOTSUP", ENOTSUP, 95);
	expect("ENOSYS", ENOSYS, 38);
	expect("ETIMEDOUT", ETIMEDOUT, 110);
	expect("ENOTEMPTY", ENOTEMPTY, 39);
	expect("ELOOP", ELOOP, 40);
	expect("EOVERFLOW", EOVERFLOW, 75);
	return fails != 0;
}

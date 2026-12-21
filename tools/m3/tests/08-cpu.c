// SPDX-License-Identifier: GPL-2.0
/* What EL0 may use on arm64 Linux: the generic timer's virtual counter and
 * frequency (CNTKCTL_EL1.EL0VCTEN, which Linux sets) and AT_HWCAP that
 * reports the CPU's real features (at least FP and AdvSIMD). */
#include <sys/auxv.h>
#include "m3.h"
int main(void)
{
	unsigned long f, a, b, hw = getauxval(AT_HWCAP);

	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f));
	__asm__ volatile("mrs %0, cntvct_el0" : "=r"(a));
	for (volatile int i = 0; i < 1000000; i++)
		;
	__asm__ volatile("mrs %0, cntvct_el0" : "=r"(b));
	CHECK(f > 1000000, "EL0 reads CNTFRQ_EL0 (%lu Hz)", f);
	CHECK(b > a, "EL0 reads CNTVCT_EL0 and it advances (%lu ticks)", b - a);
	CHECK((hw & 3) == 3, "AT_HWCAP reports FP and AdvSIMD (0x%lx)", hw);
	DONE();
}

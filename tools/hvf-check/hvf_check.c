// SPDX-License-Identifier: GPL-2.0
/*
 * hvf-check: confirm Hypervisor.framework works for this binary on this Mac.
 *
 * Creates a VM and one vCPU, runs a single `hvc #2` at EL1 with the MMU off,
 * and checks the exit is an HVC exception carrying immediate 2. This answers
 * two setup questions before M1:
 *   - is an ad-hoc signature with com.apple.security.hypervisor enough?
 *   - does a non-zero hvc immediate reach us intact?
 *
 * Usage: hvf-check [--4k]   (--4k asks for the macOS 26 4KB IPA granule)
 */
#include <Hypervisor/Hypervisor.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>

#define CHECK(x)                                                        \
	do {                                                            \
		hv_return_t r_ = (x);                                   \
		if (r_ != HV_SUCCESS) {                                 \
			fprintf(stderr, "FAIL: %s returned 0x%x%s\n", #x, \
				(unsigned)r_,                           \
				r_ == HV_DENIED ? " (HV_DENIED: missing entitlement?)" : ""); \
			return 1;                                       \
		}                                                       \
	} while (0)

static const char *granule_name(hv_ipa_granule_t g)
{
	return g == HV_IPA_GRANULE_4KB ? "4KB" : g == HV_IPA_GRANULE_16KB ? "16KB" : "?";
}

int main(int argc, char **argv)
{
	int want_4k = argc > 1 && strcmp(argv[1], "--4k") == 0;
	int hv_support = 0;
	size_t len = sizeof(hv_support);

	sysctlbyname("kern.hv_support", &hv_support, &len, NULL, 0);
	printf("kern.hv_support: %d\n", hv_support);

	uint32_t max_vcpus = 0, max_ipa = 0, def_ipa = 0;
	CHECK(hv_vm_get_max_vcpu_count(&max_vcpus));
	CHECK(hv_vm_config_get_max_ipa_size(&max_ipa));
	CHECK(hv_vm_config_get_default_ipa_size(&def_ipa));
	printf("max vCPUs: %u, IPA bits: default %u, max %u\n", max_vcpus, def_ipa, max_ipa);

	hv_vm_config_t cfg = hv_vm_config_create();
	if (__builtin_available(macOS 26.0, *)) {
		hv_ipa_granule_t g;
		CHECK(hv_vm_config_get_default_ipa_granule(&g));
		printf("default IPA granule: %s\n", granule_name(g));
		if (want_4k) {
			CHECK(hv_vm_config_set_ipa_granule(cfg, HV_IPA_GRANULE_4KB));
			CHECK(hv_vm_config_get_ipa_granule(cfg, &g));
			printf("requested IPA granule: %s\n", granule_name(g));
		}
	} else if (want_4k) {
		fprintf(stderr, "FAIL: --4k needs macOS 26\n");
		return 1;
	}

	CHECK(hv_vm_create(cfg));
	printf("hv_vm_create: ok\n");

	/* One 16K host page of guest code at IPA 0x10000. */
	const size_t size = 0x4000;
	const hv_ipa_t base = 0x10000;
	uint32_t *code = mmap(NULL, size, PROT_READ | PROT_WRITE,
			      MAP_ANON | MAP_PRIVATE, -1, 0);
	if (code == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	code[0] = 0xd4000042; /* hvc #2 */
	code[1] = 0x14000000; /* b .    */
	CHECK(hv_vm_map(code, base, size, HV_MEMORY_READ | HV_MEMORY_EXEC));

	hv_vcpu_t vcpu;
	hv_vcpu_exit_t *exit;
	CHECK(hv_vcpu_create(&vcpu, &exit, NULL));
	CHECK(hv_vcpu_set_reg(vcpu, HV_REG_PC, base));
	CHECK(hv_vcpu_set_reg(vcpu, HV_REG_CPSR, 0x3c5)); /* EL1h, DAIF masked */
	CHECK(hv_vcpu_run(vcpu));

	uint64_t esr = exit->exception.syndrome;
	unsigned ec = (unsigned)(esr >> 26) & 0x3f;
	unsigned imm = (unsigned)esr & 0xffff;
	printf("exit reason %u, ESR 0x%llx (EC 0x%x, imm %u)\n",
	       exit->reason, (unsigned long long)esr, ec, imm);

	int ok = exit->reason == HV_EXIT_REASON_EXCEPTION && ec == 0x16 && imm == 2;
	hv_vcpu_destroy(vcpu);
	hv_vm_destroy();
	puts(ok ? "PASS: hvc #2 reached the host" : "FAIL: unexpected exit");
	return ok ? 0 : 1;
}

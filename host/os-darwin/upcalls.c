// SPDX-License-Identifier: GPL-2.0
/* The kernel's upcall table. Set by the host's main once the kernel image's
 * entry point returns it; tests may point it at a mock table. */
#include <linoxs/hostabi.h>

const struct linoxs_upcalls *linoxs_up;

// SPDX-License-Identifier: GPL-2.0
// Entry for freestanding C test programs: pass the initial stack pointer
// (argc, argv..., NULL, envp..., NULL, auxv...) to cmain, exit with its result.
	.text
	.globl _start
_start:
	mov	x0, sp
	bl	cmain
	mov	x8, #94		// exit_group
	svc	#0
	b	.

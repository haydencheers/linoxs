// SPDX-License-Identifier: GPL-2.0
// hello: write(1, msg, len); exit_group(0). Pure assembly, no runtime.
	.text
	.globl _start
_start:
	mov	x0, #1
	adrp	x1, msg
	add	x1, x1, :lo12:msg
	mov	x2, #(msg_end - msg)
	mov	x8, #64		// write
	svc	#0
	mov	x0, #0
	mov	x8, #94		// exit_group
	svc	#0
	b	.

	.section .rodata
msg:	.ascii "hello from EL0 under HVF\n"
msg_end:

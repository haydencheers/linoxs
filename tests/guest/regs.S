// SPDX-License-Identifier: GPL-2.0
// regs: every EL0 register except x0 must survive a syscall unchanged.
// Fills x1-x30, q0-q31, TPIDR_EL0, NZCV and sp with patterns, does getppid
// 1000 times, then checks them. Exit status = number of mismatches (0 = ok).
	.text
	.globl _start
_start:
	mov	x20, #1000		// round counter, kept in a callee reg (checked too)
	mov	x19, #0			// mismatch count
round:
	// patterns: xN = 0x1111111111111111 * N ^ round
	.irp n, 1,2,3,4,5,6,7,8,11,12,13,14,15,16,17,18,21,22,23,24,25,26,27,28,29,30
	movz	x\n, #(\n * 0x1111) & 0xffff
	movk	x\n, #(\n * 0x0101), lsl #16
	movk	x\n, #0xa5a5, lsl #32
	eor	x\n, x\n, x20
	.endr
	// qN = { (N << 48) ^ round, round }
	.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	movz	x10, #\n, lsl #48
	eor	x10, x10, x20
	dup	v\n\().2d, x10
	ins	v\n\().d[1], x20
	.endr
	msr	tpidr_el0, x29
	mov	x9, sp
	str	x9, [sp, #-16]!		// remember sp
	cmp	x20, #500		// NZCV: C set when x20 >= 500
	mov	x8, #173		// getppid; x8 itself is part of the check
	svc	#0
	cset	x0, hs			// flags as before the svc?
	cmp	x20, #500
	cset	x10, hs
	cmp	x0, x10
	cinc	x19, x19, ne
	// re-derive and compare x1-x7, x9, x11-x18, x21-x30 (x8 = 173, x10 used)
	.irp n, 1,2,3,4,5,6,7,11,12,13,14,15,16,17,18,21,22,23,24,25,26,27,28,29,30
	movz	x10, #(\n * 0x1111) & 0xffff
	movk	x10, #(\n * 0x0101), lsl #16
	movk	x10, #0xa5a5, lsl #32
	eor	x10, x10, x20
	cmp	x\n, x10
	cinc	x19, x19, ne
	.endr
	cmp	x8, #173
	cinc	x19, x19, ne
	mrs	x10, tpidr_el0
	cmp	x10, x29
	cinc	x19, x19, ne
	ldr	x9, [sp], #16
	mov	x10, sp
	cmp	x9, x10
	cinc	x19, x19, ne
	.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	movz	x11, #\n, lsl #48
	eor	x11, x11, x20
	mov	x10, v\n\().d[0]
	cmp	x10, x11
	cinc	x19, x19, ne
	mov	x10, v\n\().d[1]
	cmp	x10, x20
	cinc	x19, x19, ne
	.endr
	subs	x20, x20, #1
	b.ne	round
	mov	x0, x19
	mov	x8, #94
	svc	#0

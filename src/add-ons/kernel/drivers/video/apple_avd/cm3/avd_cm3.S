/*
 * Copyright The Asahi Linux Contributors
 * Copyright 2026, air/OS.
 * Distributed under the terms of the MIT License.
 *
 * The firmware of the M1's video decoder's Cortex-M3, for apple_avd: it
 * turns the decode pipes' interrupts into words in mailbox 1, whose
 * interrupt reaches the AIC, so that the driver need not poll the status
 * register while a picture decodes (airos-works/haiku#293).
 *
 * What it does is Asahi Linux' avd-fw (MIT, github.com/AsahiLinux/avd-fw,
 * src/avd.c and src/irq.c, target avd-fw-v2-t0), written out in assembly
 * for the AVD of revision 2 (t8103) only, so that LLVM's assembler and
 * linker can build it without a C compiler for the Cortex-M3. The driver
 * writes the tunables itself; this firmware does not.
 *
 * The words it sends (as avd-fw's):
 *	0x100 | n	pipe n (0 to 3) decoded its part ("done")
 *	n			pipe n reported an error
 *	0x1000		the post-processing pipe is through
 *	0x10000 | x	anything else (x: 1000 + the exception, or the interrupt);
 *				the Cortex-M3 then stops in the handler
 *
 * Built by build.sh in this directory into avd_cm3_firmware.h.
 */

	.syntax unified
	.cpu cortex-m3
	.thumb

/* the Cortex-M3's view (avd-fw's reg_common.h and reg_v2.h) */
	.equ	STACK_TOP,			0x1000c000
	.equ	NVIC_ISER,			0xe000e100
	.equ	MBOX1_TX,			0x50010060
	.equ	BOOT_FLAG,			0x50010090
	.equ	DECODE_STATUS,		0x40104060
	.equ	PP_PIPE,			4		/* the post-processing pipe's slot */
	.equ	STATUS_UNKNOWN,		1
	.equ	STATUS_ERROR,		2
	.equ	STATUS_DONE,		4

	.section .vectors, "a"
	.global	vectors
vectors:
	.word	STACK_TOP
	.word	start
	.rept	14 + 141
	.word	exception
	.endr

	.text

	.thumb_func
	.global	start
start:
	/* every interrupt enabled */
	ldr		r0, =NVIC_ISER
	mov		r1, #0xffffffff
	movs	r2, #7
1:	str		r1, [r0], #4
	subs	r2, r2, #1
	bne		1b
	cpsie	i

	/* tell the driver we are up */
	ldr		r0, =BOOT_FLAG
	movs	r1, #1
	str		r1, [r0]
2:	wfi
	b		2b


/*	clear_status: r0 the pipe, r1 its status bits. The status of all pipes
	is packed into one register, five bits each; a bit is cleared by
	writing it, and is waited for to be clear. */
	.thumb_func
clear_status:
	movs	r2, #5
	muls	r2, r0, r2
	lsl		r1, r1, r2
	ldr		r2, =DECODE_STATUS
	str		r1, [r2]
1:	ldr		r3, [r2]
	tst		r3, r1
	bne		1b
	bx		lr


/*	send: r0 the word into mailbox 1 */
	.thumb_func
send:
	ldr		r1, =MBOX1_TX
	str		r0, [r1]
	bx		lr


/*	Every exception and interrupt comes here; IPSR tells which. */
	.thumb_func
exception:
	push	{r4, lr}
	mrs		r4, ipsr
	ubfx	r4, r4, #0, #9
	subs	r4, r4, #16			/* the interrupt, negative: an exception */
	blt		unexpected

	/* the post-processing pipe: 38 unknown, 40 through */
	cmp		r4, #38
	bne		1f
	movs	r0, #PP_PIPE
	movs	r1, #STATUS_UNKNOWN
	bl		clear_status
	pop		{r4, pc}
1:	cmp		r4, #40
	bne		2f
	movs	r0, #PP_PIPE
	movs	r1, #STATUS_DONE
	bl		clear_status
	mov		r0, #0x1000
	bl		send
	pop		{r4, pc}

	/* pipe n: 18 + 5n unknown, 19 + 5n error, 20 + 5n done (n 0 to 3) */
2:	subs	r0, r4, #18
	blt		unexpected
	cmp		r0, #20
	bge		unexpected
	movs	r1, #5
	udiv	r2, r0, r1			/* n */
	mls		r3, r2, r1, r0		/* what */
	mov		r0, r2
	cmp		r3, #0
	bne		3f
	movs	r1, #STATUS_UNKNOWN
	bl		clear_status
	pop		{r4, pc}
3:	cmp		r3, #1
	bne		4f
	push	{r0}
	movs	r1, #STATUS_ERROR
	bl		clear_status
	pop		{r0}
	bl		send
	pop		{r4, pc}
4:	cmp		r3, #2
	bne		unexpected
	push	{r0}
	movs	r1, #STATUS_DONE
	bl		clear_status
	pop		{r0}
	orr		r0, r0, #0x100
	bl		send
	pop		{r4, pc}

unexpected:
	mrs		r0, ipsr
	ubfx	r0, r0, #0, #9
	cmp		r0, #16
	ite		lt
	addlt	r0, r0, #1000
	subge	r0, r0, #16
	orr		r0, r0, #0x10000
	bl		send
5:	wfi
	b		5b

	.ltorg

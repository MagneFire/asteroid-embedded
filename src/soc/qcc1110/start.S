/* The vector table, which the Cortex-M0 has fixed at 0, and the start. The
 * image is written to where it runs, so there is no data to copy. */
	.syntax unified
	.cpu cortex-m0
	.thumb

	.section .vector, "a"
	.word	_stack_top
	.word	reset_handler
	.word	fault_handler
	.word	fault_handler
	.rept	12
	.word	fault_handler
	.endr
	.word	fault_handler		/* the watchdog's bark */
	.rept	31
	.word	irq_dispatch
	.endr

	.section .text.reset, "ax"
	.thumb_func
	.global	reset_handler
reset_handler:
	ldr	r0, =_stack_top
	mov	sp, r0
	ldr	r0, =_bss_start
	ldr	r1, =_bss_end
	movs	r2, #0
1:	cmp	r0, r1
	bhs	2f
	stmia	r0!, {r2}
	b	1b
2:	bl	main
	b	.
	.ltorg

/* The stacked registers tell where it was. */
	.thumb_func
	.global	fault_handler
fault_handler:
	mov	r0, sp
	bl	soc_fail
	.ltorg

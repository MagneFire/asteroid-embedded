        .syntax unified
        .arm
        .text
        .global ram_boot_jump
        .type   ram_boot_jump, %function
ram_boot_jump:
        cpsid   if
        mov     r4, r0
        mov     r5, r1
        mov     r6, r2
        bl      dcache_clean_invalidate_all
        /* Without the MMU only physical addresses work. */
        ldr     r0, =phys_offset
        ldr     r0, [r0]
        add     sp, sp, r0
        adr     r1, 1f
        add     r1, r1, r0
        bx      r1
1:      mrc     p15, 0, r0, c1, c0, 0
        bic     r0, r0, #(1 << 0) | (1 << 2)    /* M, C */
        bic     r0, r0, #(1 << 11) | (1 << 12)  /* Z, I */
        mcr     p15, 0, r0, c1, c0, 0
        dsb
        isb
        /* Lines read in since then are of the image that gets replaced. */
        bl      dcache_clean_invalidate_all
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r0, c7, c5, 6           /* BPIALL */
        mcr     p15, 0, r0, c8, c7, 0           /* TLBIALL */
        dsb
        isb
        mov     r1, r5
        mov     r2, r6
        bx      r4

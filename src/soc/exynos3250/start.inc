/* The image is never loaded over where it is linked, so it is copied in one direction. */
#include "soc.h"

        .macro  soc_entry
        mov     r8, #0
        adr     r1, 2f
        ldr     r0, =2f
        sub     r1, r1, r0                      /* loaded this far from the link address */
        ldr     r0, =_start
        add     r1, r1, r0
        ldr     r2, =__image_end
        sub     r2, r2, r0
1:      subs    r2, r2, #4
        ldrge   r3, [r1], #4
        strge   r3, [r0], #4
        bgt     1b
        dsb
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r0, c7, c5, 6           /* BPIALL */
        dsb
        isb
        ldr     pc, =2f
2:
        .endm

        .macro  soc_cpu
        mrc     p15, 0, r0, c1, c0, 1
        tst     r0, #(1 << 6)                              /* ACTLR.SMP */
        orreq   r0, r0, #(1 << 6)
        mcreq   p15, 0, r0, c1, c0, 1
        isb
        .endm

        .macro  soc_fpu
        .endm

/* What start.S does for this SoC only. The APQ8026's bootloader loads
 * the image where it is linked. The APQ8009W's puts it PHYS_OFFSET_8009
 * higher, where its DRAM starts, so the image turns the MMU on at once
 * with DRAM mapped down to the link address and the peripherals at
 * IO_8009_BASE, and goes on from there. The table it uses is outside
 * the bss, which start.S clears with the table live; mmu_init replaces
 * it. The device tree pointer moves with DRAM. The SDA429W is loaded like
 * the APQ8009W, but none of its hole may be mapped, not even for these few
 * instructions. */
#include "soc.h"

        .macro  is_a53 result, tmp      /* leaves the flags at eq if so */
        mrc     p15, 0, \result, c0, c0, 0      /* MIDR */
        ubfx    \result, \result, #4, #12
        movw    \tmp, #MIDR_PART_A53
        cmp     \result, \tmp
        .endm

        /* The Cortex-A53 has no SMP bit in ACTLR. */
        .macro  soc_cpu
        is_a53  r0, r1
        mrcne   p15, 0, r0, c1, c0, 1
        orrne   r0, r0, #(1 << 6)                          /* ACTLR.SMP */
        mcrne   p15, 0, r0, c1, c0, 1
        isb
        .endm

        /* Started from RAM, the image is above where it is linked, and the
         * MMU and the caches are off. */
        .macro  soc_relocate
        adr     r0, 88f
        ldr     r1, =88f
        sub     r0, r0, r1
        and     r1, r0, #PHYS_OFFSET_8009
        cmp     r0, r1
        beq     88f
        ldr     r2, =_start
        ldr     r3, =__image_end
        add     r0, r0, r2
        add     r2, r2, r1
        add     r3, r3, r1
87:     ldmia   r0!, {r4, r5, r9, r10}
        stmia   r2!, {r4, r5, r9, r10}
        cmp     r2, r3
        blo     87b
        dsb
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r0, c7, c5, 6           /* BPIALL */
        dsb
        isb
        ldr     r0, =88f
        add     r0, r0, r1
        bx      r0
88:
        .endm

        .macro  soc_entry
        soc_relocate
        adr     r0, 90f
        ldr     r1, =90f
        subs    r9, r0, r1
        beq     90f
        ldr     sp, =__stack_svc_top
        add     sp, sp, r9
        bl      dcache_clean_invalidate_all
        mrc     p15, 0, r0, c1, c0, 0
        bic     r0, r0, #(1 << 0) | (1 << 2)               /* M, C */
        bic     r0, r0, #(1 << 11) | (1 << 12) | (1 << 13) /* Z, I, V */
        mcr     p15, 0, r0, c1, c0, 0
        isb
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r0, c8, c7, 0           /* TLBIALL */
        dsb
        isb
        soc_cpu

        ldr     r0, =__mmu_boot
        add     r0, r0, r9
        mov     r1, #0
        mov     r2, #4096
91:     subs    r2, r2, #1
        str     r1, [r0, r2, lsl #2]
        bne     91b
        /* DRAM at the link address, and where it is, for the next few
         * instructions after the MMU goes on. */
        ldr     r3, =0x1c0e                     /* MMU_RAM */
        orr     r3, r3, r9
        add     r4, r0, r9, lsr #18
        is_a53  r5, r10
        moveq   r5, #1
        movne   r5, #0
        mov     r1, #0
92:     cmp     r5, #0
        beq     95f
        cmp     r1, #(HOLE_429_BASE >> 20)
        blo     95f
        cmp     r1, #(HOLE_429_END >> 20)
        blo     96f
95:     str     r3, [r0, r1, lsl #2]
        str     r3, [r4, r1, lsl #2]
96:     add     r3, r3, #0x100000
        add     r1, r1, #1
        cmp     r1, #(DRAM_END >> 20)
        blo     92b
        ldr     r3, =0x0c16                     /* MMU_DEVICE */
        mov     r1, #(IO_8009_BASE >> 20)
93:     str     r3, [r0, r1, lsl #2]
        add     r3, r3, #0x100000
        add     r1, r1, #1
        cmp     r1, #((IO_8009_BASE + IO_8009_SIZE) >> 20)
        blo     93b
        ldr     r3, =(RAMOOPS_8009_PHYS | 0x1c0e)  /* the log, as mmu_init maps it */
        cmp     r5, #0
        ldrne   r3, =(RAMOOPS_429_PHYS | 0x1c02)
        str     r3, [r0, #((RAMOOPS_BASE >> 20) << 2)]

        mov     r1, #0
        mcr     p15, 0, r1, c2, c0, 2           /* TTBCR N=0 */
        mcr     p15, 0, r0, c2, c0, 0           /* TTBR0 */
        mov     r1, #1
        mcr     p15, 0, r1, c3, c0, 0           /* DACR: domain 0 client */
        mov     r1, #0
        mcr     p15, 0, r1, c8, c7, 0           /* TLBIALL */
        dsb
        isb
        mrc     p15, 0, r1, c1, c0, 0
        orr     r1, r1, #(1 << 0)               /* M */
        mcr     p15, 0, r1, c1, c0, 0
        isb
        ldr     pc, =94f
94:     ldr     r0, =phys_offset
        str     r9, [r0]
        cmp     r8, #0
        subne   r8, r8, r9
        mov     r7, #1
90:
        .endm

        .macro  soc_fpu
        .endm

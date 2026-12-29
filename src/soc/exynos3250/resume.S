/* Power down through the secure side; both ways back enter at resume_entry, MMU off. */
#include "soc.h"

#define SMC_SAVE        -6
#define SMC_SHUTDOWN    -7
#define SMC_SLEEP       -3
#define TYPE_CORE       0
#define TYPE_CLUSTER    1
#define STATE_IDLE      1

        .syntax unified
        .arm
        .fpu    neon-vfpv4
        .arch_extension sec
        .text

        .global secure_call
        .type   secure_call, %function
secure_call:
        push    {r4-r11, lr}
        dsb
        smc     #0
        pop     {r4-r11, pc}

        /* r0 = 0 for AFTR, 1 for the sleep. Returns 1 if there was no power down. */
        .global core_power_down
        .type   core_power_down, %function
core_power_down:
        push    {r3-r11, lr}
        vpush   {d8-d15}
        vmrs    r1, fpscr
        mrs     r2, cpsr
        push    {r0-r3}
        ldr     r12, =resume_ctx
        mrc     p15, 0, r2, c1, c0, 0           /* SCTLR */
        mrc     p15, 0, r3, c2, c0, 0           /* TTBR0 */
        mrc     p15, 0, r4, c2, c0, 2           /* TTBCR */
        mrc     p15, 0, r5, c3, c0, 0           /* DACR */
        mrc     p15, 0, r6, c12, c0, 0          /* VBAR */
        mrc     p15, 0, r7, c1, c0, 2           /* CPACR */
        vmrs    r8, fpexc
        mrc     p15, 0, r9, c10, c2, 0          /* PRRR */
        mrc     p15, 0, r10, c10, c2, 1         /* NMRR */
        mov     r11, sp
        stmia   r12!, {r2-r11}
        mrc     p15, 0, r2, c1, c0, 1           /* ACTLR */
        str     r2, [r12]
        mov     r4, r0
        /* No stores from here to the power down: they would stay in the cache. */
        bl      dcache_clean_invalidate_all
        cmp     r4, #0
        bne     1f
        mov     r0, #SMC_SAVE
        mov     r1, #TYPE_CORE
        mov     r2, #STATE_IDLE
        mov     r3, #0
        smc     #0
        mov     r0, #SMC_SHUTDOWN
        mov     r1, #TYPE_CLUSTER
        mov     r2, #STATE_IDLE
        mov     r3, #0
        smc     #0
        b       2f
1:      mov     r0, #SMC_SLEEP
        mov     r1, #0
        mov     r2, #0
        mov     r3, #0
        smc     #0
        /* The secure side may have taken the core out of coherency. */
2:      ldr     r12, =resume_ctx
        ldr     sp, [r12, #36]
        mrc     p15, 0, r0, c1, c0, 1
        tst     r0, #(1 << 6)
        orreq   r0, r0, #(1 << 6)
        mcreq   p15, 0, r0, c1, c0, 1
        mov     r0, #0
        mcr     p15, 0, r0, c8, c7, 0           /* TLBIALL */
        dsb
        isb
        mov     r0, #1
        b       3f

        /* S-Boot takes a resume address only with this word before it. */
        .align  2
        .word   0x2bedf00d
        .global resume_entry
        .type   resume_entry, %function
resume_entry:
        cpsid   aif, #0x13
        /* First the watchdog, for a hang from here on, then no resume for its reset. */
        ldr     r0, =WDT_BASE
        mov     r1, #0
        str     r1, [r0, #0x00]
        ldr     r3, =PMU_WDT_RESET_DISABLE
        ldr     r2, [r3]
        bic     r2, r2, #(1 << 20)
        str     r2, [r3]
        ldr     r2, [r3, #(PMU_WDT_RESET_MASK - PMU_WDT_RESET_DISABLE)]
        bic     r2, r2, #(1 << 20)
        str     r2, [r3, #(PMU_WDT_RESET_MASK - PMU_WDT_RESET_DISABLE)]
        ldr     r2, =WDT_COUNT_MAX
        str     r2, [r0, #0x04]
        str     r2, [r0, #0x08]
        ldr     r2, =WDT_CON_GUARD
        str     r2, [r0, #0x00]
        ldr     r0, =SYSRAM_NS
        str     r1, [r0, #SYSRAM_SLEEP_FLAG]
        str     r1, [r0, #SYSRAM_AFTR_FLAG]
        ldr     r0, =(RAMOOPS_STAGE_BASE + 12)
        ldr     r2, =0x656d7372                 /* "rsme" */
        str     r2, [r0]
        dsb
        mcr     p15, 0, r1, c8, c7, 0           /* TLBIALL */
        mcr     p15, 0, r1, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r1, c7, c5, 6           /* BPIALL */
        dsb
        isb
        ldr     r12, =resume_ctx
        ldmia   r12!, {r2-r11}
        mcr     p15, 0, r3, c2, c0, 0
        mcr     p15, 0, r4, c2, c0, 2
        mcr     p15, 0, r5, c3, c0, 0
        mcr     p15, 0, r6, c12, c0, 0
        mcr     p15, 0, r7, c1, c0, 2
        isb
        vmsr    fpexc, r8
        mcr     p15, 0, r9, c10, c2, 0
        mcr     p15, 0, r10, c10, c2, 1
        ldr     r3, [r12]
        mrc     p15, 0, r0, c1, c0, 1
        teq     r0, r3
        mcrne   p15, 0, r3, c1, c0, 1
        dsb
        isb
        mcr     p15, 0, r2, c1, c0, 0           /* MMU and caches back on */
        isb
        cps     #0x12
        ldr     sp, =__stack_irq_top
        cps     #0x17
        ldr     sp, =__stack_abt_top
        cps     #0x1b
        ldr     sp, =__stack_und_top
        cps     #0x11
        ldr     sp, =__stack_fiq_top
        cps     #0x13
        mov     sp, r11
        mov     r0, #0
3:      pop     {r1-r4}
        vmsr    fpscr, r2
        msr     cpsr_cx, r3
        vpop    {d8-d15}
        pop     {r3-r11, pc}
        .ltorg

        .bss
        .align  6
resume_ctx:
        .space  64

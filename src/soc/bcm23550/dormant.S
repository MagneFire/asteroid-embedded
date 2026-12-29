/* Full dormant: the processor island powered off by the CDC, with the
 * boot ROM's secure side told first so that it comes back through the
 * ROM to dormant_entry with the MMU off.
 *
 * dormant_suspend() saves what the core loses, turns the data
 * cache off and empties it, tells the secure side and waits for an
 * interrupt. It returns 0 after a power-down, 1 if the wait ended with
 * the power still on, and 2 with the secure side's answer above it if
 * that refused. Nothing is written to memory while the cache is off: a
 * kept L2 may hold the same line, and would win once the cache is back.
 *
 * Cores 1 to 3 only exist to be out of the way. Each waits with its
 * interrupts masked, woken by one software interrupt to look at
 * secondary_ctl again, and with dormant asked for powers itself down
 * through the CDC, which only then lets core 0 take the cluster down.
 * They run with the MMU and the caches off and without a stack. */
#include "soc.h"

        .syntax unified
        .arm
        .fpu    neon-vfpv4

#define SSAPI_DORMANT_ENTRY     0x01000000
#define SSAPI_RET_FROM_INT      4
#define SEC_EXIT_NORMAL         1
#define SMC_TRIES               16

#define CDC_STATUS              0x10
#define CDC_RED                 1
#define CDC_REDCAN              2
#define CDC_CDCE                3
#define CDC_SDEC                6
#define ST_RUN_NRFD             0x00000030
#define ST_RFD_RFDLC            0x00000140
#define ST_CENE                 0x00000080
#define ST_CEOK                 0x00000800
#define ST_RESUME_WAIT          0x00400204      /* full, core and short not ready */
#define ST_BUSY                 0x005df9c0      /* the CDC's busy states, as sleep.c sets them */
#define ST_RESUME_SLAVE         0x00010408      /* full, core and short as a slave */

#define GICC_CTLR               0x00
#define GICC_PMR                0x04
#define GICC_IAR                0x0c
#define GICC_EOIR               0x10
#define GICD_ISENABLER0         0x100
#define GICD_ICENABLER0         0x180
#define GICD_ICPENDR0           0x280
#define GICD_CPENDSGIR          0xf10

#define CHIPREG_BOOT_2ND_ADDR   0x178
#define CHIPREG_DORMANT_ADDR0   0x1c0
#define CHIPREG_DORMANT_ADDR1   0x1c4

/* secondary_parked, one word per core in each row. */
#define SEC_PARKED              0
#define SEC_FUTILE              16
#define SEC_DORMANT             32
#define SEC_DEAF                48
#define FUTILE_MAX              64

        /* Cleans and invalidates the data cache by set and way from
         * level 0 to \last, without a stack. Uses r0-r8. */
        .macro  dcache_flush_levels last
        mov     r8, #0
1:      mcr     p15, 2, r8, c0, c0, 0           /* CSSELR */
        isb
        mrc     p15, 1, r1, c0, c0, 0           /* CCSIDR */
        and     r2, r1, #7
        add     r2, r2, #4                      /* log2(line) */
        ldr     r4, =0x3ff
        ands    r4, r4, r1, lsr #3              /* ways - 1 */
        clz     r5, r4
        ldr     r7, =0x7fff
        ands    r7, r7, r1, lsr #13             /* sets - 1 */
2:      mov     r3, r4
3:      orr     r0, r8, r3, lsl r5
        orr     r0, r0, r7, lsl r2
        mcr     p15, 0, r0, c7, c14, 2          /* DCCISW */
        subs    r3, r3, #1
        bge     3b
        subs    r7, r7, #1
        bge     2b
        dsb
        add     r8, r8, #2
        cmp     r8, #(\last * 2)
        ble     1b
        mov     r8, #0
        mcr     p15, 2, r8, c0, c0, 0
        isb
        .endm

        .text
        .global dormant_suspend
        .type   dormant_suspend, %function
dormant_suspend:
        push    {r3-r11, lr}
        vpush   {d8-d15}
        vmrs    r1, fpscr
        mrs     r2, cpsr
        push    {r0-r3}                         /* pad, FPSCR, CPSR, pad */
        ldr     r12, =dormant_ctx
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
        mrc     p15, 0, r3, c13, c0, 1          /* CONTEXTIDR */
        mrc     p15, 0, r4, c13, c0, 2          /* TPIDRURW */
        mrc     p15, 0, r5, c13, c0, 3          /* TPIDRURO */
        mrc     p15, 0, r6, c13, c0, 4          /* TPIDRPRW */
        mrc     p15, 2, r7, c0, c0, 0           /* CSSELR */
        stmia   r12, {r2-r7}
        ldr     r0, =dormant_ctx
        mov     r1, #DORMANT_CTX_SIZE
        bl      dcache_clean_invalidate_range

        mrc     p15, 0, r9, c1, c0, 0           /* SCTLR, for a wait that ends early */
        mov     r11, sp
        dsb
        bic     r0, r9, #(1 << 2)               /* C */
        mcr     p15, 0, r0, c1, c0, 0
        isb
        dcache_flush_levels 0
        mrc     p15, 0, r0, c1, c0, 1
        bic     r0, r0, #(1 << 6)               /* ACTLR.SMP */
        mcr     p15, 0, r0, c1, c0, 1
        isb

        mov     r10, #SMC_TRIES
7:      ldr     r4, =SSAPI_DORMANT_ENTRY
        mov     r5, #3                          /* IRQ and FIQ stay off in there */
        ldr     r6, =(SEC_BUFFER_BASE + SEC_API_PARAMS)
        .arch_extension sec
        smc     #0
        cmp     r12, #SEC_EXIT_NORMAL
        beq     8f
        subs    r10, r10, #1
        bne     7b
        mov     r10, r12, lsl #8
        orr     r10, r10, #2
        b       9f
8:      wfi
        mov     r10, #1
9:      mrc     p15, 0, r0, c1, c0, 1
        orr     r0, r0, #(1 << 6)
        mcr     p15, 0, r0, c1, c0, 1
        isb
        mcr     p15, 0, r9, c1, c0, 0
        isb
        mov     sp, r11
        mov     r0, r10
        b       dormant_return

        /* Where the ROM sends every core after a power-down. */
        .global dormant_entry
        .type   dormant_entry, %function
dormant_entry:
        cpsid   aif, #0x13
        mrc     p15, 0, r0, c0, c0, 5           /* MPIDR */
        ands    r0, r0, #3
        bne     secondary_park
        mov     r0, #0
        mcr     p15, 0, r0, c8, c7, 0           /* TLBIALL */
        mcr     p15, 0, r0, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r0, c7, c5, 6           /* BPIALL */
        dsb
        isb
        ldr     r12, =dormant_ctx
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
        mov     r9, r2
        ldmia   r12, {r2-r7}
        mrc     p15, 0, r0, c1, c0, 1
        teq     r0, r2
        mcrne   p15, 0, r2, c1, c0, 1
        mcr     p15, 0, r3, c13, c0, 1
        mcr     p15, 0, r4, c13, c0, 2
        mcr     p15, 0, r5, c13, c0, 3
        mcr     p15, 0, r6, c13, c0, 4
        mcr     p15, 2, r7, c0, c0, 0
        dsb
        isb
        mcr     p15, 0, r9, c1, c0, 0           /* MMU and caches back on */
        isb
        ldr     pc, =1f
1:      cps     #0x12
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
dormant_return:
        pop     {r1-r4}
        vmsr    fpscr, r2
        msr     cpsr_cx, r3
        vpop    {d8-d15}
        pop     {r3-r11, pc}
        .ltorg

        /* A service of the secure side that returns: r0 = which, r1 =
         * where its exit code goes. It may ask to be entered again. */
        .global sec_call
        .type   sec_call, %function
sec_call:
        push    {r4-r10, lr}
        mov     r4, r0
        mov     r9, r1
        mov     r10, #SMC_TRIES
1:      mov     r5, #3
        ldr     r6, =SEC_BOUNCE_BASE
        smc     #0
        cmp     r12, #SEC_EXIT_NORMAL
        beq     2f
        mov     r4, #SSAPI_RET_FROM_INT
        subs    r10, r10, #1
        bne     1b
2:      str     r12, [r9]
        pop     {r4-r10, pc}
        .ltorg

        .global secondary_park
        .type   secondary_park, %function
secondary_park:
        cpsid   aif, #0x13
        mrc     p15, 0, r4, c0, c0, 5
        and     r4, r4, #3
        ldr     r5, =CDC_BASE
        add     r5, r5, r4, lsl #2
        ldr     r6, =secondary_parked
        add     r6, r6, r4, lsl #2
        ldr     r7, =secondary_ctl
        ldr     r8, =GICC_BASE
        ldr     r9, =GICD_BASE
        mov     r10, #0                         /* not out of a wait */

        mov     r1, #0x10000
1:      ldr     r0, [r5, #CDC_STATUS]
        ldr     r2, =ST_RESUME_WAIT
        tst     r0, r2
        beq     2f
        subs    r1, r1, #1
        bne     1b
2:      mov     r2, #CDC_SDEC                   /* to RUN, as at boot */
        str     r2, [r5]

        /* Only the software interrupt that core 0 wakes this one with
         * may signal it, or the wait ends at once: the private
         * peripheral ones off and whatever is pending cleared. */
        mov     r0, #0
        str     r0, [r8, #GICC_CTLR]
        ldr     r0, =0xfffffffe
        str     r0, [r9, #GICD_ICENABLER0]
        mov     r0, #1
        str     r0, [r9, #GICD_ISENABLER0]
        mvn     r0, #0
        str     r0, [r9, #GICD_ICPENDR0]
        add     r1, r9, #GICD_CPENDSGIR
        str     r0, [r1]
        str     r0, [r1, #4]
        str     r0, [r1, #8]
        str     r0, [r1, #12]
        ldr     r0, [r6, #SEC_DEAF]
        cmp     r0, #0
        bne     secondary_deaf
        mov     r0, #0xff
        str     r0, [r8, #GICC_PMR]
        mov     r0, #1
        str     r0, [r8, #GICC_CTLR]
        ldr     r0, [r6, #SEC_PARKED]
        add     r0, r0, #1
        str     r0, [r6, #SEC_PARKED]
        dsb

secondary_look:
        mov     r1, #16
3:      ldr     r0, [r8, #GICC_IAR]
        ldr     r2, =0x3ff
        and     r2, r2, r0
        cmp     r2, #1020
        bhs     4f
        str     r0, [r8, #GICC_EOIR]
        subs    r1, r1, #1
        bne     3b
        /* Woken with nothing to take, or by what does not go away:
         * something other than core 0 keeps its interrupt line up. A
         * core that would only spin stops listening for good. */
4:      cmp     r10, #0
        beq     5f
        cmp     r1, #16
        cmpne   r1, #0
        bne     5f
        ldr     r0, [r6, #SEC_FUTILE]
        add     r0, r0, #1
        str     r0, [r6, #SEC_FUTILE]
        cmp     r0, #FUTILE_MAX
        bhs     secondary_stop
5:      mov     r11, #32
6:      ldr     r0, [r7]
        cmp     r0, #0
        beq     secondary_wait
        /* A pending interrupt makes the CDC refuse, and core 0 may
         * signal again while this one is still trying. */
        ldr     r0, [r8, #GICC_IAR]
        ldr     r2, =0x3ff
        and     r2, r2, r0
        cmp     r2, #1020
        strlo   r0, [r8, #GICC_EOIR]
        ldr     r0, [r5, #CDC_STATUS]
        tst     r0, #ST_CEOK
        bne     secondary_down
        /* Still waiting to be let out of a dormant exit that came after
         * the poll at parking gave up. */
        ldr     r2, =ST_RESUME_SLAVE
        tst     r0, r2
        movne   r0, #CDC_SDEC
        strne   r0, [r5]
        ldrne   r0, [r5, #CDC_STATUS]
        tst     r0, #ST_RUN_NRFD
        beq     secondary_wait
        mov     r0, #CDC_RED
        str     r0, [r5]
        ldr     r0, [r5, #CDC_STATUS]
        tst     r0, #ST_RFD_RFDLC
        bne     8f
        /* Refused while another core is on its way in or out, which
         * takes microseconds: a fixed wait here, with the caches off,
         * would outlast core 0's. */
        ldr     r2, =ST_BUSY
        ldr     r3, =CDC_BASE
        mov     r1, #0x400
7:      ldr     r0, [r3, #CDC_STATUS]
        ldr     r12, [r3, #(CDC_STATUS + 4)]
        orr     r0, r0, r12
        ldr     r12, [r3, #(CDC_STATUS + 8)]
        orr     r0, r0, r12
        ldr     r12, [r3, #(CDC_STATUS + 12)]
        orr     r0, r0, r12
        tst     r0, r2
        beq     9f
        subs    r1, r1, #1
        bne     7b
9:      subs    r11, r11, #1
        bne     6b
        b       secondary_wait
8:      mov     r0, #CDC_CDCE
        str     r0, [r5]
        ldr     r0, [r5, #CDC_STATUS]
        tst     r0, #ST_CEOK
        bne     secondary_down
        tst     r0, #(ST_CENE | ST_RFD_RFDLC)
        movne   r0, #CDC_REDCAN
        strne   r0, [r5]
        b       secondary_wait

        /* With the CDC's word the power goes at the wait, and the ROM
         * needs to know where to come back to. */
secondary_down:
        ldr     r0, =dormant_entry
        ldr     r1, =CHIPREG_BASE
        str     r0, [r1, #CHIPREG_BOOT_2ND_ADDR]
        str     r0, [r1, #CHIPREG_DORMANT_ADDR0]
        str     r0, [r1, #CHIPREG_DORMANT_ADDR1]
        ldr     r0, [r6, #SEC_DORMANT]
        add     r0, r0, #1
        str     r0, [r6, #SEC_DORMANT]
        mrc     p15, 0, r0, c1, c0, 1
        bic     r0, r0, #(1 << 6)
        mcr     p15, 0, r0, c1, c0, 1
        isb
        dsb
        wfi
        ldr     r0, [r6, #SEC_FUTILE]
        add     r0, r0, #1
        str     r0, [r6, #SEC_FUTILE]
        cmp     r0, #FUTILE_MAX
        blo     secondary_park
        b       secondary_stop

secondary_wait:
        dsb
        wfi
        mov     r10, #1
        b       secondary_look

secondary_stop:
        mov     r0, #1
        str     r0, [r6, #SEC_DEAF]
        mov     r0, #0
        str     r0, [r8, #GICC_CTLR]
secondary_deaf:
        dsb
        wfi
        b       secondary_deaf
        .ltorg

        .bss
        .align  6
        .global dormant_ctx
dormant_ctx:
        .space  DORMANT_CTX_SIZE
        .align  6

/* What start.S does for this SoC only. u-boot loads the image where a
 * boot header says, or at 0x82008000 for a `fastboot boot`, and enters
 * it there with the MMU and the data cache off, so the first thing is
 * to move to where the image is linked. The device tree goes to the top
 * of the image's region before that: wherever u-boot left it, the copy,
 * the bss or the stacks could land on it. u-boot puts the tree where the
 * boot partition's header says, which is address 0 with AsteroidOS
 * installed, so a null pointer is looked at like any other. Nothing here
 * uses a stack. */
#include "soc.h"

#define TREE_MAX        0x100000
#define TREE_COPY       (IMG_END - TREE_MAX)
#define LOW_TREE_END    0x00040000

        /* r0 = to, r1 = from, r2 = bytes; they may overlap. Uses r3. */
        .macro  move_words
        add     r2, r2, #3
        bic     r2, r2, #3
        cmp     r0, r1
        beq     3f
        bhi     2f
1:      subs    r2, r2, #4
        ldrge   r3, [r1], #4
        strge   r3, [r0], #4
        bgt     1b
        b       3f
2:      add     r1, r1, r2
        add     r0, r0, r2
4:      subs    r2, r2, #4
        ldrge   r3, [r1, #-4]!
        strge   r3, [r0, #-4]!
        bgt     4b
3:
        .endm

        .macro  soc_entry
        /* Clear u-boot's ramdump sentinel before touching anything else. */
        ldr     r0, =S1_RESTART_BASE
        ldr     r1, =S1_RESTART_MAGIC
        ldr     r2, =S1_REASON_FASTBOOT
        str     r1, [r0]
        str     r2, [r0, #4]
        dsb

        /* Validate the incoming FDT pointer; pass NULL to C on any mismatch. */
        mov     r4, r8
        mov     r8, #0
        tst     r4, #3
        bne     5f
        ldr     r5, =LOW_TREE_END
        cmp     r4, r5
        blo     7f
        ldr     r0, =DRAM_BASE
        cmp     r4, r0
        blo     5f
        ldr     r5, =DRAM_END
        cmp     r4, r5
        bhs     5f
7:      sub     r3, r5, r4
        cmp     r3, #8
        blo     5f
        ldr     r0, [r4]
        ldr     r1, =0xedfe0dd0                 /* the tree's magic, as it reads here */
        cmp     r0, r1
        bne     5f
        ldr     r2, [r4, #4]
        rev     r2, r2
        cmp     r2, #8
        blo     5f
        cmp     r2, #TREE_MAX
        bhi     5f
        add     r0, r2, #3
        bic     r0, r0, #3
        cmp     r0, r3
        bhi     5f
        ldr     r0, =TREE_COPY
        mov     r1, r4
        mov     r8, r0
        move_words
5:      adr     r1, 6f
        ldr     r0, =6f
        sub     r1, r1, r0                      /* loaded this far from the link address */
        ldr     r0, =_start
        add     r1, r1, r0
        ldr     r2, =__image_end
        sub     r2, r2, r0
        move_words
        dsb
        mov     r0, #0
        mcr     p15, 0, r0, c7, c5, 0           /* ICIALLU */
        mcr     p15, 0, r0, c7, c5, 6           /* BPIALL */
        dsb
        isb
        ldr     pc, =6f
6:
        .endm

        .macro  soc_cpu
        mrc     p15, 0, r0, c1, c0, 1
        orr     r0, r0, #(1 << 6)                          /* ACTLR.SMP */
        mcr     p15, 0, r0, c1, c0, 1
        isb
        .endm

        .macro  soc_fpu
        .endm

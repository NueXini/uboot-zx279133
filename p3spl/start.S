/*
 * p3spl: minimal P3 first-stage (SPL) skeleton for SK-D840N / ZX279133.
 *
 * BootROM loads the 2 MiB boot image to SRAM 0x200000 and jumps to
 * 0x200800 (payload start = header 0x800). We are linked at 0x200800.
 *
 * This is an OFFLINE-ONLY skeleton. Do not write it to NAND: the BootROM
 * header validation rules (length/fields) are still unknown.
 */

    .section .text.entry, "ax"
    .global _start
_start:
    ldr     x0, =0x20f000              /* stack top, below EL3 blob at 0x210000 */
    mov     sp, x0

    /* Install a 2 KiB-aligned trap table only when running at EL3. */
    adrp    x0, vectors
    add     x0, x0, :lo12:vectors
    mrs     x1, currentel
    lsr     x1, x1, #2
    cmp     x1, #3
    b.ne    1f
    msr     vbar_el3, x0
1:
    /* Zero BSS */
    adrp    x1, __bss_start
    add     x1, x1, :lo12:__bss_start
    adrp    x2, __bss_end
    add     x2, x2, :lo12:__bss_end
2:
    cmp     x1, x2
    b.hs    3f
    str     xzr, [x1], #8
    b       2b
3:
    bl      spl_main
4:
    wfi
    b       4b

    /* 16-entry ARMv8 exception vector table: every entry parks. */
    .section .text.vectors, "ax"
    .balign 2048
vectors:
    .rept 512
    b       .
    .endr

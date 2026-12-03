/* Keep the Stage 4 enable bit out of Sony's backup of CP record 0x30072.
 * Two original calls copy the 256-byte G record: into BK RAM under lock,
 * and into the optional backup notification packet. Only edit the copy. */
    .syntax unified
    .cpu cortex-a9
    .thumb
    .text

    .global cp_backup_ram_copy
    .thumb_func
cp_backup_ram_copy:
    movw    ip, #0x72
    movt    ip, #0x3
    cmp     sb, ip                  /* Backup_write's record key */
    beq     .Lcheck_source
    b       .Lstock_copy

    .global cp_backup_notify_copy
    .thumb_func
cp_backup_notify_copy:
    movw    ip, #0x72
    movt    ip, #0x3
    cmp     sl, ip                  /* Backup notification's record key */
    bne     .Lstock_copy

.Lcheck_source:
    movw    ip, #0xeea0
    movt    ip, #0x199
    cmp     r1, ip
    bne     .Lstock_copy
    cmp.w   r2, #0x100
    bne     .Lstock_copy
    push    {r4, lr}
    mov     r4, r0
    blx     stock_backup_memcpy
    ldrb.w  r1, [r4, #0xf0]
    bic     r1, r1, #0x10
    strb.w  r1, [r4, #0xf0]
    pop     {r4, pc}

.Lstock_copy:
    ldr     ip, =stock_backup_memcpy
    bx      ip
    .ltorg

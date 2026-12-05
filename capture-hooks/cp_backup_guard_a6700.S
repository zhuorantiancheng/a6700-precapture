/* Keep active frame and trigger controls out of Sony's backup of record 0x30072.
 * Two original calls copy the 256-byte G record: into BK RAM under lock,
 * and into the optional backup notification packet. Only edit the copy. */
    .syntax unified
    .cpu cortex-a9
    .thumb
    .text

    .global cp_backup_ram_copy
    .thumb_func
cp_backup_ram_copy:
    mov     r3, sb                  /* Backup_write's record key */
    b       .Lcheck_key

    .global cp_backup_notify_copy
    .thumb_func
cp_backup_notify_copy:
    mov     r3, sl                  /* Notification's record key */
.Lcheck_key:
    movw    ip, #0x72
    movt    ip, #0x3
    cmp     r3, ip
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
    adds    r4, #0xf0
    ldrb    r1, [r4]
    bic     r1, r1, #0x10
    strb    r1, [r4]
    ldrb    r1, [r4, #1]
    cmp     r1, #0x11
    beq     .Lclear_trigger
    cmp     r1, #0x21
    beq     .Lclear_trigger
    cmp     r1, #0x41
    bne     .Lreturn
.Lclear_trigger:
    bic     r1, r1, #1
    strb    r1, [r4, #1]
.Lreturn:
    pop     {r4, pc}

.Lstock_copy:
    ldr     ip, =stock_backup_memcpy
    bx      ip
    .ltorg

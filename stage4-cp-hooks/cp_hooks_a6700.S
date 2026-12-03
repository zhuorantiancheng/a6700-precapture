/*
 * Sony ILCE-6700 (Ver.2.00) Stage 4 Pre-Capture CP RAM Hooks (ARMv7-A Cortex-A9 Thumb-2)
 *
 * Linked in natively executable CP .text RAM (0x00128000..0x00C13000, r3=0xf, XN=0):
 *   Code slot: 0x00551200 .. <= 0x00551C4F (<= 2640 B inside audited UART bk dead code, v5.7.2)
 *   Data RAM:  0x01ABD800 .. 0x01ABFDFF (9,728 B inside dead UART bk .bss scratch 0x01ABD7D8..0x01ABFDFF; 256B/8B aligned, outside VDF::SubsystemDataDev* 0x012066E8..0x0121B5D7, inside UIPC v4 RW .bss 0x011DA000..0x01ACF674)
 *
 * Stock CP patch sites (4 x 4 bytes = 16 bytes total, patched in RAM only via Pilot UIPC v4):
 *   1) 0x004761B2 (Stage 5 selector): stock `d5f8bc0b` (ldr.w r0, [r5, #0xbbc]) -> b.w cp_prequeue_hook
 *   2) 0x00AF98CA (VDF + complete):   stock `d7f752f1` (bl #0x6d0b72)           -> b.w cp_vdf_token_hook
 *   3) 0x00AF5968 (TS prune site):    stock `79f5e8b0` (b.w #0x46eb3c)          -> b.w cp_raw_pressure_hook
 *   4) 0x00AFAE44 (0x1002 lamp/exp):  stock `f0b503af` (push {r4..r7,lr}; add r7,sp,#0xc) -> b.w cp_lamp_filter_hook
 *
 * State header layout at 0x01ABD800 (64 bytes):
 *   +0x00 magic                 (0x50524334 = "PRC4")
 *   +0x04 flags                 (bit0=prequeue, bit1=vdf_split, bit2=raw_pressure, bit3=lamp_filter)
 *   +0x08 raw_headroom          (requested RAW slots; pressure can increase the reserve)
 *   +0x0C raw_min_keep          (default 2, clamped >=2 -> never prune at/below raw_min_keep)
 *   +0x10 preq_reroute_cnt      (Stage 5 kind==2 rerouted to precap seq 9)
 *   +0x14 preq_pass_cnt         (Stage 5 normal frames passed through)
 *   +0x18 vdf_pub_cnt           (Stage 4 native completion token publishes)
 *   +0x1C vdf_hit_cnt           (Stage 6 token hits resuming deferred 0x0046A5D9)
 *   +0x20 vdf_pass_cnt          (Normal or Stage-4 guard-rejected frames passed through)
 *   +0x24 vdf_ring_overwrite    (Ring wrap overwrites; expected 0)
 *   +0x28 raw_prune_cnt         (Extra frames pruned by RAW pressure)
 *   +0x2C raw_peak_ref          (Watermark: max effective RAW weight max(0,[0x1C]-[0x20]-raw_u_base))
 *   +0x30 raw_peak_q            (Watermark: max [ctrl+0x0C])
 *   +0x34 vdf_ring_cursor       (0..31 next write slot)
 *   +0x38 last_frame_id         (Last Stage 4 frame_id published)
 *   +0x3C last_pool_lim         (Last [0x0198AE7C+0x24] pool weight capacity observed)
 *
 * VDF token ring at 0x01ABD840 (32 slots x 8 bytes = 256 bytes, 8-byte aligned):
 *   slot[i] = { uint32_t frame_obj; uint32_t frame_id; }  (0,0 => empty, dmb ish + ldrexd/strexd)
 *
 * State tail at 0x01ABD940 (STATE_BASE + 0x140):
 *   +0x00 lamp_filtered_cnt     (Stage 4 kind==2 0x1002 calls skipped by cp_lamp_filter_hook)
 *   +0x04 raw_u_base            (AP-reconciled baseline of AP-freed RAW weight subtracted from [0x1C]-[0x20])
 */

    .syntax unified
    .arch armv7-a
    .cpu cortex-a9
    .thumb

    .equ STATE_BASE,          0x01ABD800
    .equ TOKEN_RING_BASE,     0x01ABD840
    .equ TOKEN_SLOTS,         32
    .equ STATE_MAGIC,         0x50524334  /* "PRC4" */

    .equ OFF_MAGIC,           0x00
    .equ OFF_FLAGS,           0x04
    .equ OFF_RAW_HEADROOM,    0x08
    .equ OFF_RAW_MIN_KEEP,    0x0C
    .equ OFF_PREQ_REROUTE,    0x10
    .equ OFF_PREQ_PASS,       0x14
    .equ OFF_VDF_PUB,         0x18
    .equ OFF_VDF_HIT,         0x1C
    .equ OFF_VDF_PASS,        0x20
    .equ OFF_VDF_OVERWRITE,   0x24
    .equ OFF_RAW_PRUNE,       0x28
    .equ OFF_RAW_PEAK_REF,    0x2C
    .equ OFF_RAW_PEAK_Q,      0x30
    .equ OFF_RING_CURSOR,     0x34
    .equ OFF_LAST_FID,        0x38
    .equ OFF_LAST_POOL_LIM,   0x3C
    .equ OFF_TAIL_LAMP_FILT,  0x140     /* 0x01ABD940: lamp_filtered_cnt */
    .equ OFF_TAIL_RAW_U_BASE, 0x144     /* 0x01ABD944: AP-reconciled raw_u baseline */

    .equ RAW_POOL_BASE,       0x0198AE7C
    .equ RAW_POOL_ALLOC_OFF,  0x1C
    .equ RAW_POOL_FREE_OFF,   0x20
    .equ RAW_POOL_LIM_OFF,    0x24
    .equ RAW_POOL_REF_OFF,    0x2C
    .equ CTRL_TAIL_OFF,       0x08
    .equ CTRL_QCNT_OFF,       0x0C

    .equ FRAME_ID_OFF,        0x210
    .equ FRAME_MODE_OFF,      0x218
    .equ FRAME_FLAG_9F5_OFF,  0x9F5
    .equ FRAME_BBC_OFF,       0xBBC
    .equ FRAME_FLAG_5C18_OFF, 0x5C18
    .equ FRAME_RAW_FMT_OFF,   0x5ECC
    .equ FRAME_FLAG_6080_OFF, 0x6080
    .equ FRAME_ERR_6184_OFF,  0x6184
    .equ FRAME_KIND_OFF,      0x66F0

    .equ G_FLAG_73_ADDR,      0x0199EF13  /* 0x0199EEA0 + 0x73 */
    .equ CAP_MGR_MODE_ADDR,   0x01986608

    .section .text.hooks, "ax", %progbits

/* ============================================================================
 * HOOK 1: cp_prequeue_hook (entry @ 0x00551200)
 * Patched site: 0x004761B2 (Stage 5 selector, stock `ldr.w r0, [r5, #0xbbc]`)
 * Live regs: r4 (out ptr), r5 (frame_obj), r6 (0x66f0), r7..r11, sp, lr
 * Scratch:   r0, r1, r2, r3, r12
 * ============================================================================ */
    .balign 4
    .global cp_prequeue_hook
    .thumb_func
cp_prequeue_hook:
    movw    r1, #:lower16:STATE_BASE
    movt    r1, #:upper16:STATE_BASE
    ldr     r2, [r1, #OFF_MAGIC]
    movw    r3, #:lower16:STATE_MAGIC
    movt    r3, #:upper16:STATE_MAGIC
    cmp     r2, r3
    bne     .Lpreq_stock
    ldr     r2, [r1, #OFF_FLAGS]
    tst     r2, #1
    beq     .Lpreq_stock

    /* Check frame_obj != NULL && frame_obj[0x66F0] == 2 (Timeshift kind) */
    cbz     r5, .Lpreq_stock
    movw    r2, #FRAME_KIND_OFF
    ldr     r0, [r5, r2]
    cmp     r0, #2
    bne     .Lpreq_normal

    /* Stacked sensor (bbc==4) already ran 0x48B720 in Stage 4 -> use stock seq 9 */
    ldr.w   r0, [r5, #FRAME_BBC_OFF]
    cmp     r0, #4
    beq     .Lpreq_stock

    /* alpha6700 (bbc!=4): route to 9-step precap seq adding 0x48B57C Stage_BranchForLvRead */
    ldr     r2, [r1, #OFF_PREQ_REROUTE]
    adds    r2, #1
    str     r2, [r1, #OFF_PREQ_REROUTE]
    b.w     .Lpreq_a6700_seq9

.Lpreq_normal:
    ldr     r2, [r1, #OFF_PREQ_PASS]
    adds    r2, #1
    str     r2, [r1, #OFF_PREQ_PASS]

.Lpreq_stock:
    /* Execute displaced stock instruction and return to 0x004761B6 */
    ldr.w   r0, [r5, #FRAME_BBC_OFF]
    b.w     sym_stage5_resume          /* -> 0x004761B6: cmp r0, #4; bne 0x4761c8 */


/* ============================================================================
 * HOOK 2: cp_vdf_token_hook (ELF-resolved target, no hardcoded .org)
 * Patched site: 0x00AF98CA (inside 0x00AF98C2, stock `bl #0x6d0b72`)
 * Stack frame already set up by 0x00AF98C2: push {r4,r6,r7,lr}; sub sp,#0x18; r4=work_item
 * Uses dmb ish + ldrexd/strexd/clrex (zero cpsid/mrs/msr; SMP-safe across CP cores).
 * Must preserve: r4..r11, sp, lr across every exit path!
 * ============================================================================ */
    .balign 4
    .global cp_vdf_token_hook
    .thumb_func
cp_vdf_token_hook:
    cmp     r4, #0
    beq.w   .Lvdf_stock
    ldr     r1, [r4]                   /* r1 = frame_obj */
    cmp     r1, #0
    beq.w   .Lvdf_stock

    movw    r0, #:lower16:STATE_BASE
    movt    r0, #:upper16:STATE_BASE
    ldr     r2, [r0, #OFF_MAGIC]
    movw    r3, #:lower16:STATE_MAGIC
    movt    r3, #:upper16:STATE_MAGIC
    cmp     r2, r3
    bne.w   .Lvdf_stock
    ldr     r2, [r0, #OFF_FLAGS]
    tst     r2, #2
    beq.w   .Lvdf_stock

    ldr     r3, [r4, #0x20]            /* work_item->stage */
    cmp     r3, #4
    beq     .Lvdf_check_frame
    cmp     r3, #6
    beq     .Lvdf_check_frame
    b.w     .Lvdf_stock

.Lvdf_check_frame:
    /* Only track Timeshift frames (kind == 2) with bbc == 0 (non-stacked) */
    movw    r2, #FRAME_KIND_OFF
    ldr     r3, [r1, r2]
    cmp     r3, #2
    bne.w   .Lvdf_normal_count
    ldr.w   r3, [r1, #FRAME_BBC_OFF]
    cmp     r3, #0
    bne.w   .Lvdf_normal_count

    /* Stage 6 ALWAYS checks the token ring (bypasses Stage-4 mutable guards so
     * mid-flight mode/error transitions never leak tokens or double-run VDF). */
    ldr     r3, [r4, #0x20]
    cmp     r3, #6
    beq     .Lvdf_stage6_claim

    /* Stage 4 full safety guards (exact 7 frame + 2 global a7c2 cp_vdf_token.S parity;
     * +0x6080==1 is verified via 0x0046A2C2 -> 0x00AF1C0E(mode==1) == 1). */
    ldr.w   r3, [r1, #FRAME_MODE_OFF]  /* +0x218 == 1 (continuous Hi+/precap mode) */
    cmp     r3, #1
    bne.w   .Lvdf_normal_count
    movw    r2, #FRAME_FLAG_9F5_OFF
    ldrb    r3, [r1, r2]               /* +0x9F5 == 0 */
    cmp     r3, #0
    bne.w   .Lvdf_normal_count
    movw    r2, #FRAME_FLAG_5C18_OFF
    ldr     r3, [r1, r2]               /* +0x5C18 == 0 */
    cmp     r3, #0
    bne.w   .Lvdf_normal_count
    movw    r2, #FRAME_FLAG_6080_OFF
    ldr     r3, [r1, r2]               /* +0x6080 == 1 */
    cmp     r3, #1
    bne.w   .Lvdf_normal_count
    movw    r2, #FRAME_ERR_6184_OFF
    ldr     r3, [r1, r2]               /* (+0x6184 & 0xBF) == 0 */
    tst     r3, #0xBF
    bne.w   .Lvdf_normal_count
    movw    r2, #:lower16:G_FLAG_73_ADDR
    movt    r2, #:upper16:G_FLAG_73_ADDR
    ldrb    r3, [r2]                   /* (G[0x73] & 1) == 0 */
    tst     r3, #1
    bne.w   .Lvdf_normal_count
    movw    r2, #:lower16:CAP_MGR_MODE_ADDR
    movt    r2, #:upper16:CAP_MGR_MODE_ADDR
    ldr     r3, [r2]                   /* [0x01986608] in {3, 4} */
    subs    r3, #3
    cmp     r3, #1
    bhi.w   .Lvdf_normal_count

    /* Stage 4: scan atomically for duplicate (frame_obj, frame_id) before VDF */
    push    {r5, r6, r8, sb, sl, r12}
    mov     sl, r0                     /* sl = STATE_BASE */
    mov     r5, r1                     /* r5 = frame_obj */
    ldr.w   r6, [r5, #FRAME_ID_OFF]    /* r6 = frame_id */
    dmb     ish
    movw    r8, #:lower16:TOKEN_RING_BASE
    movt    r8, #:upper16:TOKEN_RING_BASE
    movs    r12, #0
.Ls4_dup_scan:
    ldrexd  r2, r3, [r8]
    clrex
    cmp     r2, r5
    bne     .Ls4_dup_next
    cmp     r3, r6
    beq     .Ls4_already_tracked
.Ls4_dup_next:
    adds    r8, #8
    adds    r12, #1
    cmp     r12, #TOKEN_SLOTS
    blo     .Ls4_dup_scan

    /* Stage 4: execute early VDF Finish FIRST (preserving callee-saved r4, r5, r6, r8, sb, sl). */
    bl      sym_device_state_getter    /* displaced stock `bl #0x6d0b72` */
    ldr     r1, [r0]
    ldr     r1, [r1, #0x1c]
    blx     r1

    /* Publish (frame_obj, frame_id) into first empty slot starting at cursor via ldrexd/strexd */
    ldr     r12, [sl, #OFF_RING_CURSOR]
    and     r12, r12, #(TOKEN_SLOTS - 1)
    movs    r0, #0                     /* tries = 0 */
    movw    r1, #:lower16:TOKEN_RING_BASE
    movt    r1, #:upper16:TOKEN_RING_BASE
    dmb     ish
.Ls4_find_empty:
    add     r8, r12, r0
    and     r8, r8, #(TOKEN_SLOTS - 1)
    add.w   r8, r1, r8, lsl #3
.Ls4_retry_empty:
    ldrexd  r2, r3, [r8]
    orrs    sb, r2, r3
    beq     .Ls4_try_store_empty
    clrex
    cmp     r2, r5
    bne     .Ls4_next_empty
    cmp     r3, r6
    beq     .Ls4_done_no_pub
.Ls4_next_empty:
    adds    r0, #1
    cmp     r0, #TOKEN_SLOTS
    blo     .Ls4_find_empty

    /* Ring full: overwrite cursor slot atomically */
    add.w   r8, r1, r12, lsl #3
.Ls4_overwrite_retry:
    ldrexd  r2, r3, [r8]
    cmp     r2, r5
    bne     .Ls4_do_overwrite
    cmp     r3, r6
    bne     .Ls4_do_overwrite
    clrex
    b       .Ls4_done_no_pub
.Ls4_do_overwrite:
    strexd  sb, r5, r6, [r8]
    cmp     sb, #0
    bne     .Ls4_overwrite_retry
    ldr     r2, [sl, #OFF_VDF_OVERWRITE]
    adds    r2, #1
    str     r2, [sl, #OFF_VDF_OVERWRITE]
    movs    r0, #0
    b       .Ls4_pub_meta

.Ls4_try_store_empty:
    strexd  sb, r5, r6, [r8]
    cmp     sb, #0
    bne     .Ls4_retry_empty

.Ls4_pub_meta:
    dmb     ish
    add     r12, r12, r0
    adds    r12, #1
    and     r12, r12, #(TOKEN_SLOTS - 1)
    str     r12, [sl, #OFF_RING_CURSOR]
    str     r6, [sl, #OFF_LAST_FID]
    ldr     r2, [sl, #OFF_VDF_PUB]
    adds    r2, #1
    str     r2, [sl, #OFF_VDF_PUB]

.Ls4_done_no_pub:
    pop     {r5, r6, r8, sb, sl, r12}
    b.w     sym_vdf_epilogue           /* -> 0x00AF98FE: defer 0x0046A5D9 to Stage 6 */

.Ls4_already_tracked:
    pop     {r5, r6, r8, sb, sl, r12}
    b.w     sym_vdf_epilogue           /* Repeated Stage 4 call: VDF already done, leave token */

.Lvdf_stage6_claim:
    push    {r5, r6, r8, sb, sl, r12}
    mov     sl, r0                     /* sl = STATE_BASE */
    mov     r5, r1                     /* r5 = frame_obj */
    ldr.w   r6, [r5, #FRAME_ID_OFF]    /* r6 = frame_id */
    dmb     ish
    movw    r8, #:lower16:TOKEN_RING_BASE
    movt    r8, #:upper16:TOKEN_RING_BASE
    movs    r12, #0
.Ls6_scan:
    ldrexd  r2, r3, [r8]
    cmp     r2, r5
    bne     .Ls6_clrex
    cmp     r3, r6
    bne     .Ls6_clrex
    movs    r0, #0
    movs    r1, #0
    strexd  sb, r0, r1, [r8]
    cmp     sb, #0
    bne     .Ls6_scan
    dmb     ish
    ldr     r1, [sl, #OFF_VDF_HIT]
    adds    r1, #1
    str     r1, [sl, #OFF_VDF_HIT]
    pop     {r5, r6, r8, sb, sl, r12}
    b.w     sym_vdf_job_resume         /* -> 0x00AF98D4: run 0x0046A5D9 */

.Ls6_clrex:
    clrex
    adds    r8, #8
    adds    r12, #1
    cmp     r12, #TOKEN_SLOTS
    blo     .Ls6_scan

    /* Late Stage 6 call with no published token -> full native path */
    pop     {r5, r6, r8, sb, sl, r12}
    b       .Lvdf_stock

.Lvdf_normal_count:
    ldr     r2, [r0, #OFF_VDF_PASS]
    adds    r2, #1
    str     r2, [r0, #OFF_VDF_PASS]

.Lvdf_stock:
    bl      sym_device_state_getter    /* displaced stock `bl #0x6d0b72` */
    b.w     sym_vdf_resume             /* -> 0x00AF98CE: ldr r1,[r0]; ldr r1,[r1,#0x1c]; blx r1; ... */


/* ============================================================================
 * HOOK 3: cp_raw_pressure_hook (ELF-resolved target, no hardcoded .org)
 * Patched site: 0x00AF5968 (tail-call `b.w #0x46eb3c` = Timeshift_CheckNoNeedInstance(ctrl))
 * Uses real weighted RAW occupancy [0x1C]-[0x20] vs [0x24] and frame[+0x5ECC] weight.
 * ============================================================================ */
    .balign 4
    .global cp_raw_pressure_hook
    .thumb_func
cp_raw_pressure_hook:
    push    {r4, r5, r6, r7, r8, sb, sl, lr}
    mov     r4, r0                     /* r4 = ctrl */

    /* 1. Always run stock Timeshift_CheckNoNeedInstance(ctrl) first */
    bl      sym_ts_check_no_need       /* 0x0046EB3C */

    cmp     r4, #0
    beq.w   .Lraw_done
    movw    r5, #:lower16:STATE_BASE
    movt    r5, #:upper16:STATE_BASE
    ldr     r0, [r5, #OFF_MAGIC]
    movw    r1, #:lower16:STATE_MAGIC
    movt    r1, #:upper16:STATE_MAGIC
    cmp     r0, r1
    bne.w   .Lraw_done
    ldr     r0, [r5, #OFF_FLAGS]
    tst     r0, #4
    beq.w   .Lraw_done

    /* 2. Read real RAW pool [0x0198AE7C]: alloc(+0x1C), free(+0x20), cap(+0x24) */
    movw    r6, #:lower16:RAW_POOL_BASE
    movt    r6, #:upper16:RAW_POOL_BASE
    ldr     r1, [r6, #RAW_POOL_ALLOC_OFF]
    ldr     r3, [r6, #RAW_POOL_FREE_OFF]
    cmp     r1, r3
    ite     hs
    subhs   r1, r1, r3                 /* r1 = used_u = alloc - free */
    movlo   r1, #0
    /* Subtract AP-reconciled baseline (saved frames freed by AP never increment CP pool.free) */
    ldr.w   r3, [r5, #OFF_TAIL_RAW_U_BASE]
    cmp     r1, r3
    ite     hs
    subhs   r1, r1, r3                 /* r1 = eff_u = max(0, used_u - raw_u_base) */
    movlo   r1, #0
    ldr     r0, [r6, #RAW_POOL_LIM_OFF]   /* r0 = pool_cap (weight units, NOT clamped at 64!) */
    ldr     r2, [r4, #CTRL_QCNT_OFF]      /* r2 = q_count */

    str     r0, [r5, #OFF_LAST_POOL_LIM]
    ldr     r3, [r5, #OFF_RAW_PEAK_REF]
    cmp     r1, r3
    it      hi
    strhi   r1, [r5, #OFF_RAW_PEAK_REF]
    ldr     r3, [r5, #OFF_RAW_PEAK_Q]
    cmp     r2, r3
    it      hi
    strhi   r2, [r5, #OFF_RAW_PEAK_Q]

    cmp     r0, #0
    beq.w   .Lraw_done

    /* min_keep = max(OFF_RAW_MIN_KEEP, 2) */
    ldr     r7, [r5, #OFF_RAW_MIN_KEEP]
    cmp     r7, #2
    it      lo
    movlo   r7, #2
    cmp     r2, #0
    beq.w   .Lraw_done

    /* Inspect tail node [ctrl+0x08] -> wi(+0x08) -> fobj(+0x00) -> raw_fmt(+0x5ECC) */
    ldr     r3, [r4, #CTRL_TAIL_OFF]
    cmp     r3, #0
    beq.w   .Lraw_done
    add     sl, r4, #4
    cmp     r3, sl
    beq.w   .Lraw_done
    ldr     r3, [r3, #8]
    cmp     r3, #0
    beq.w   .Lraw_done
    ldr     r3, [r3]
    cmp     r3, #0
    beq.w   .Lraw_done
    movw    sb, #FRAME_RAW_FMT_OFF
    ldr     r3, [r3, sb]

    /* Map exact a6700 0x0046C638 RAW format weights (incl. 0x31E & 0x320) */
    movw    sb, #0x0504
    movt    sb, #0x0005
    cmp     r3, sb
    beq     .Lraw_w1
    movw    sb, #0x0505
    movt    sb, #0x0005
    cmp     r3, sb
    beq     .Lraw_w2
    movw    sb, #0x031E
    cmp     r3, sb
    beq     .Lraw_w2
    movw    sb, #0x056E
    movt    sb, #0x0005
    cmp     r3, sb
    beq     .Lraw_w4
    movw    sb, #0x0320
    cmp     r3, sb
    beq     .Lraw_w4
    b.w     .Lraw_done                 /* JPEG (0) or unrecognized -> no RAW prune */

.Lraw_w1:
    movs    sb, #1
    b       .Lraw_got_w
.Lraw_w2:
    movs    sb, #2
    b       .Lraw_got_w
.Lraw_w4:
    movs    sb, #4

.Lraw_got_w:
    /* One allocation ahead of saturation, reclaim the cached frames needed
     * to make room for two allocations. The normal min_keep must not prevent
     * release when those very frames can make the difference. Discard is
     * asynchronous: budget against this snapshot, not an immediate free. */
    subs    r6, r0, r1
    bcc     .Lraw_full
    cmp     r6, sb
    bhi     .Lraw_normal_budget
    blo     .Lraw_full
    mov.w   r8, #1
    b       .Lraw_critical_prune
.Lraw_full:
    mov.w   r8, #2
.Lraw_critical_prune:
    movs    r7, #0
    b       .Lraw_prune_loop

.Lraw_normal_budget:
    /* The 2-slot profile needs a third slot to absorb an in-flight frame
     * before the asynchronous discard has returned its allocation. */
    ldr     r3, [r5, #OFF_RAW_HEADROOM]
    cmp     r3, #3
    it      lo
    movlo   r3, #3
    mul     r3, sb, r3                 /* r3 = headroom_u */

    /* Rule A: if pool_cap > headroom_u && q_count*weight > pool_cap - headroom_u, prune up to 4 */
    mov.w   r8, #0
    cmp     r0, r3
    bls     .Lraw_check_b
    subs    sl, r0, r3                 /* sl = max_q_weight */
    mul     r6, r2, sb                 /* r6 = q_count * weight */
    cmp     r6, sl
    bls     .Lraw_check_b
.Lraw_calc_a_loop:
    cmp     r6, sl
    bls     .Lraw_prune_loop
    cmp     r2, r7
    bls     .Lraw_prune_loop
    add.w   r8, r8, #1
    subs    r2, r2, #1
    subs    r6, r6, sb
    cmp     r8, #4
    blo     .Lraw_calc_a_loop
    b       .Lraw_prune_loop

.Lraw_check_b:
    /* Rule B (async-safe reactive): used_u > pool_cap || (pool_cap - used_u) < headroom_u -> prune 1 */
    cmp     r1, r0
    bhi     .Lraw_trigger_b
    subs    r6, r0, r1
    cmp     r6, r3
    bhs     .Lraw_done
.Lraw_trigger_b:
    mov.w   r8, #1

.Lraw_prune_loop:
    cmp     r8, #0
    beq     .Lraw_done
    ldr     r2, [r4, #CTRL_QCNT_OFF]
    cmp     r2, r7
    bls     .Lraw_done
    mov     r0, r4
    movs    r1, #1                     /* discard = 1 */
    bl      sym_ts_deque               /* 0x0046EC58 */
    ldr     r0, [r5, #OFF_RAW_PRUNE]
    adds    r0, #1
    str     r0, [r5, #OFF_RAW_PRUNE]
    sub.w   r8, r8, #1
    b       .Lraw_prune_loop

.Lraw_done:
    pop     {r4, r5, r6, r7, r8, sb, sl, pc}


/* ============================================================================
 * a6700 Stage 5 Pre-Capture Descriptor Tail + 9-Step Sequence
 * ============================================================================ */
    .balign 4
.Lpreq_a6700_seq9:
    /* Emit stock Stage 5 seq 9 trace calls (matches 0x004761FC..0x00476212) */
    mov     r0, r5
    movs    r1, #5
    movs    r2, #9
    bl      sym_trace_stage_seq        /* 0x00AFE360(frame_obj, 5, 9) */
    mov     r0, r5
    movs    r1, #5
    movs    r2, #9
    bl      sym_debug_stage_rec        /* 0x0049AEB8(frame_obj, 5, 9) */

    /* Copy 20-byte stock Stage 5 table[9] @ 0x0199B9E8, replacing [+8] with cp_stage5_precap_seq|1 */
    movw    r0, #0xb9e8
    movt    r0, #0x0199
    ldm.w   r0, {r1, r2, r3, r5, r6}
    movw    r3, #:lower16:cp_stage5_precap_seq
    movt    r3, #:upper16:cp_stage5_precap_seq
    orr     r3, r3, #1                 /* Thumb bit 0 = 1 */
    stm     r4!, {r1, r2, r3, r5, r6}
    ldr     r8, [sp], #4
    pop     {r4, r5, r6, r7, pc}

    .balign 4
    .global cp_stage5_precap_seq
    .thumb_func
cp_stage5_precap_seq:
    ldrb.w  r1, [r0, #0x27]
    cmp     r1, #8
    bhi     .Ls5_done
    tbb     [pc, r1]
.Ls5_tbb:
    .byte   (.Ls5_0 - .Ls5_tbb) / 2
    .byte   (.Ls5_1 - .Ls5_tbb) / 2
    .byte   (.Ls5_2 - .Ls5_tbb) / 2
    .byte   (.Ls5_3 - .Ls5_tbb) / 2
    .byte   (.Ls5_4 - .Ls5_tbb) / 2
    .byte   (.Ls5_5 - .Ls5_tbb) / 2
    .byte   (.Ls5_6 - .Ls5_tbb) / 2
    .byte   (.Ls5_7 - .Ls5_tbb) / 2
    .byte   (.Ls5_8 - .Ls5_tbb) / 2
    .balign 2
.Ls5_done:
    movs    r0, #5
    bx      lr
.Ls5_0:
    b.w     sym_s5_48f9b4
.Ls5_1:
    b.w     sym_s5_48b57c              /* Stage_BranchForLvRead -> Stage 0x12 -> 0x13(0x4000) -> 0x14(0x8000) */
.Ls5_2:
    b.w     sym_s5_afc192
.Ls5_3:
    b.w     sym_s5_490bac
.Ls5_4:
    b.w     sym_s5_48d444              /* Stage_WaitCallback_PreReviewBranch (0x4000) */
.Ls5_5:
    b.w     sym_s5_48d324              /* Stage_PreReview_YC_Free */
.Ls5_6:
    b.w     sym_s5_48cb50              /* Stage_WaitCallback_OpdBranch (0x8000) */
.Ls5_7:
    b.w     sym_s5_af9810
.Ls5_8:
    b.w     sym_s5_af97ba              /* Timeshift enqueue */

/* ============================================================================
 * HOOK 4: cp_lamp_filter_hook (ELF-resolved target)
 * Patched site: 0x00AFAE44 (stock `f0b503af` = push {r4..r7,lr}; add r7,sp,#0xc)
 * Filters Stage 4 kind==2 calls passing all 7 frame safety guards so 0x1002 is
 * only emitted in Stage 6 for saved frames (matching a7c2 cp_lamp_filter.S).
 * Scratch: r1, r2, r3, r12; must preserve r0 on passthrough and r4..r11,sp,lr.
 * ============================================================================ */
    .balign 4
    .global cp_lamp_filter_hook
    .thumb_func
cp_lamp_filter_hook:
    cbz     r0, .Llamp_stock
    ldr     r1, [r0, #0x20]            /* work_item->stage */
    cmp     r1, #4
    bne     .Llamp_stock
    ldr     r1, [r0]                   /* frame_obj */
    cbz     r1, .Llamp_stock
    movw    r2, #FRAME_KIND_OFF        /* 0x66F0 == 2 */
    ldr     r3, [r1, r2]
    cmp     r3, #2
    bne     .Llamp_stock
    ldr.w   r3, [r1, #FRAME_MODE_OFF]  /* 0x218 == 1 */
    cmp     r3, #1
    bne     .Llamp_stock
    ldr.w   r3, [r1, #FRAME_BBC_OFF]   /* 0xBBC == 0 */
    cmp     r3, #0
    bne     .Llamp_stock
    movw    r2, #FRAME_FLAG_9F5_OFF    /* 0x9F5 == 0 */
    ldrb    r3, [r1, r2]
    cmp     r3, #0
    bne     .Llamp_stock
    movw    r2, #FRAME_FLAG_5C18_OFF   /* 0x5C18 == 0 */
    ldr     r3, [r1, r2]
    cmp     r3, #0
    bne     .Llamp_stock
    movw    r2, #FRAME_FLAG_6080_OFF   /* 0x6080 == 1 */
    ldr     r3, [r1, r2]
    cmp     r3, #1
    bne     .Llamp_stock
    movw    r2, #FRAME_ERR_6184_OFF    /* (0x6184 & 0xBF) == 0 */
    ldr     r3, [r1, r2]
    tst     r3, #0xBF
    bne     .Llamp_stock
    movw    r2, #:lower16:STATE_BASE
    movt    r2, #:upper16:STATE_BASE
    ldr     r3, [r2, #OFF_MAGIC]
    movw    r12, #:lower16:STATE_MAGIC
    movt    r12, #:upper16:STATE_MAGIC
    cmp     r3, r12
    bne     .Llamp_stock
    ldr     r3, [r2, #OFF_FLAGS]
    tst     r3, #8                     /* bit 3 = lamp_filter */
    beq     .Llamp_stock
    ldr.w   r3, [r2, #OFF_TAIL_LAMP_FILT]  /* STATE_TAIL+0x00 = lamp_filtered_cnt */
    adds    r3, #1
    str.w   r3, [r2, #OFF_TAIL_LAMP_FILT]
    movs    r0, #0
    bx      lr
.Llamp_stock:
    push    {r4, r5, r6, r7, lr}
    add     r7, sp, #0xc
    b.w     sym_lamp_resume            /* -> 0x00AFAE48 */

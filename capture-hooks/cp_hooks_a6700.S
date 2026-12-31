/*
 * Sony ILCE-6700 (Ver.2.00) Stage 4 Pre-Capture CP RAM Hooks (ARMv7-A Cortex-A9 Thumb-2)
 *
 * Linked in natively executable CP .text RAM (0x00128000..0x00C13000, r3=0xf, XN=0):
 *   Code slot: 0x005511A0 .. 0x00551BF7 inside UART bk s/x/y/z dead code; the backup guard follows at 0x00551BF8.
 *   The count hooks take 0x005511A0 .. 0x005511FF, all other hooks start at 0x00551200.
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
 *   +0x1C start_open_seq        (sequence that sent CAPTURE_START 0x1000 and no count 0x1007 yet)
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
    .equ OFF_S1_STATE,        0x148     /* 1: native press passed; 2: press masked */
    .equ OFF_DRIVE_EPOCH,     0x14C
    .equ OFF_DRIVE_ACK,       0x150
    .equ OFF_DRAIN_DRIVE,     0x154
    .equ TRACE_CONTROL,       STATE_BASE + 0x158
    .equ OFF_START_OPEN_SEQ,  0x15C     /* sequence with a CAPTURE_START but no count yet; 0: none */
    .equ TRACE_RECORDS,       0x01ABF400
    .equ TRACE_CAPACITY,      64

    /* Trace is a bounded journal. AP publishes a new nonzero session in the
     * high halfword; CP reserves the low-halfword index with an exclusive
     * store. The session and index are published in each record last. */
    .macro trace_frame phase, frame, detail
        push    {r0-r3, r12, lr}
        mov     r2, \detail
        mov     r0, \frame
        mov.w   r1, #\phase
        bl      cp_trace_mark
        pop     {r0-r3, r12, lr}
    .endm

    .macro trace_step phase, target
        push    {r1, r2}
        mov.w   r1, #\phase
        ldr     r2, 99f
        b.n     cp_trace_step
        .balign 4
99:     .word   \target
    .endm
    .equ CTRL_SESSION_ADDR,   0x01991788 /* CTRL+0x1C */
    .equ OFF_ARMED_DRIVE,     0x1C0     /* 0: unset; 1: Hi+; 2: Hi; 3: drive changed */
    .equ OFF_HI_DROP_PUB,     0x1C4
    .equ OFF_HI_DROP_HIT,     0x1C8
    .equ OFF_HI_DROP_FAIL,    0x1CC
    .equ ARMED_HI,            2
    .equ TOKEN_DROP_TAG,      1        /* Pointer is aligned; same frame ID still matches. */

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
    .equ DRIVE_TYPE_ADDR,    0x015BF484
    .equ DRIVE_SPEED_ADDR,   0x015BF488
    .equ DRIVE_CONTINUOUS,   1
    .equ DRIVE_HI_PLUS,      3
    .equ DRIVE_HI,           0
    .equ PRECAP_GATE_ADDR,   0x0199EF90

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
    mov     r0, r5
    bl      cp_find_frame_token
    cbz     r0, .Lpreq_stock
    movw    r1, #:lower16:STATE_BASE
    movt    r1, #:upper16:STATE_BASE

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
    beq.w   .Lvdf_stage6_claim
    b.w     .Lvdf_stock

.Lvdf_check_frame:
    trace_frame 5, r1, r3
    /* Only track Timeshift frames (kind == 2) with bbc == 0 (non-stacked) */
    movw    r2, #FRAME_KIND_OFF
    ldr     r3, [r1, r2]
    cmp     r3, #2
    bne.w   .Lvdf_normal_count
    ldr.w   r3, [r1, #FRAME_BBC_OFF]
    cmp     r3, #0
    it      ne
    cmpne   r3, #3                     /* AsyncLv also falls through to Stage 5 when non-stacked */
    bne.w   .Lvdf_normal_count

    movw    r2, #FRAME_FLAG_9F5_OFF
    ldrb    r3, [r1, r2]               /* +0x9F5 == 0 */
    cmp     r3, #0
    bne.w   .Lvdf_reject_stage4
    movw    r2, #FRAME_FLAG_5C18_OFF
    ldr     r3, [r1, r2]               /* +0x5C18 == 0 */
    cmp     r3, #0
    bne.w   .Lvdf_reject_stage4
    movw    r2, #FRAME_ERR_6184_OFF
    ldr     r3, [r1, r2]               /* (+0x6184 & 0xBF) == 0 */
    tst     r3, #0xBF
    bne.w   .Lvdf_reject_stage4
    movw    r2, #:lower16:G_FLAG_73_ADDR
    movt    r2, #:upper16:G_FLAG_73_ADDR
    ldrb    r3, [r2]                   /* (G[0x73] & 1) == 0 */
    tst     r3, #1
    bne.w   .Lvdf_reject_stage4

    /* Preserve the actual mode and sequence flag. A normal-mode first
     * frame can arrive before the native timeshift mode is committed. */
    movw    r2, #FRAME_FLAG_6080_OFF
    ldr     r3, [r1, r2]
    ldr.w   r2, [r1, #FRAME_MODE_OFF]
    cmp     r2, #2
    bhi.w   .Lvdf_reject_stage4
    cmp     r2, #0
    beq     .Lvdf_check_uncommitted
    rsb     r2, r2, #2
    cmp     r3, r2
    bne.w   .Lvdf_reject_stage4
    movw    r2, #:lower16:CAP_MGR_MODE_ADDR
    movt    r2, #:upper16:CAP_MGR_MODE_ADDR
    ldr     r3, [r2]                   /* [0x01986608] in {3, 4} */
    trace_frame 7, r1, r3
    cmp     r3, #0
    beq     .Lvdf_try_hi_drop
    subs    r3, #3
    cmp     r3, #1
    bhi.w   .Lvdf_reject_stage4
    movs    r12, #0
    b       .Lvdf_track_frame

.Lvdf_check_uncommitted:
    cmp     r3, #0
    bne.w   .Lvdf_reject_stage4
.Lvdf_try_hi_drop:
    /* This still needs VDF/LV processing and one native RAW return.
     * Keep it out of the saving sequence and the preview queue. */
    push    {r0, r1, r2, r3, r12, lr}
    bl      cp_hi_preview_active
    cmp     r0, #1
    pop     {r0, r1, r2, r3, r12, lr}
    bne.w   .Lvdf_reject_stage4
    movs    r12, #TOKEN_DROP_TAG

.Lvdf_track_frame:
    /* Stage 4: scan atomically for duplicate (frame_obj, frame_id) before VDF */
    push    {r5, r6, r8, sb, sl, r12}
    mov     sl, r0                     /* sl = STATE_BASE */
    orr     r5, r1, r12                /* r5 = frame_obj plus optional discard bit */
    ldr.w   r6, [r1, #FRAME_ID_OFF]    /* r6 = frame_id */
    dmb     ish
    movw    r8, #:lower16:TOKEN_RING_BASE
    movt    r8, #:upper16:TOKEN_RING_BASE
    movs    r12, #0
.Ls4_dup_scan:
    ldrexd  r2, r3, [r8]
    clrex
    eor     sb, r2, r5
    lsrs    sb, sb, #1
    bne     .Ls4_dup_next
    cmp     r3, r6
    beq     .Ls4_done_no_pub          /* existing token owns VDF and completion */
.Ls4_dup_next:
    adds    r8, #8
    adds    r12, #1
    cmp     r12, #TOKEN_SLOTS
    blo     .Ls4_dup_scan

    /* Reserve a token before calling VDF. A full ring must keep old ownership. */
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
    eor     sb, r2, r5
    lsrs    sb, sb, #1
    bne     .Ls4_next_empty
    cmp     r3, r6
    beq     .Ls4_done_no_pub
.Ls4_next_empty:
    adds    r0, #1
    cmp     r0, #TOKEN_SLOTS
    blo     .Ls4_find_empty

    mov     r0, sl
    bic     r1, r5, #TOKEN_DROP_TAG
    pop     {r5, r6, r8, sb, sl, r12}
    b       .Lvdf_reject_stage4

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
    tst     r5, #TOKEN_DROP_TAG
    beq     .Ls4_finish_vdf
    ldr.w   r2, [sl, #OFF_HI_DROP_PUB]
    adds    r2, #1
    str.w   r2, [sl, #OFF_HI_DROP_PUB]
.Ls4_finish_vdf:
    trace_frame 8, r5, r6
    bl      sym_device_state_getter
    ldr     r1, [r0]
    ldr     r1, [r1, #0x1c]
    blx     r1
    trace_frame 9, r5, r0

.Ls4_done_no_pub:
    pop     {r5, r6, r8, sb, sl, r12}
    b.w     sym_vdf_epilogue           /* -> 0x00AF98FE: defer 0x0046A5D9 to Stage 6 */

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
    bic     r0, r2, #TOKEN_DROP_TAG
    cmp     r0, r5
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
    tst     r2, #TOKEN_DROP_TAG
    beq     .Ls6_resume
    ldr.w   r1, [sl, #OFF_HI_DROP_HIT]
    adds    r1, #1
    str.w   r1, [sl, #OFF_HI_DROP_HIT]
.Ls6_resume:
    trace_frame 11, r5, r1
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

.Lvdf_reject_stage4:
    push    {r0-r3, r12, lr}
    pkhbt   r2, r2, r3, lsl #16      /* low halves of the rejected guard operands */
    mov     r0, r1
    mov.w   r1, #6
    bl      cp_trace_mark
    pop     {r0-r3, r12, lr}
    /* This invocation has selected the full stock completion. Restore the
     * regular still kind before Stage 5 so it cannot select Timeshift again. */
    movw    r2, #FRAME_KIND_OFF
    movs    r3, #1
    str     r3, [r1, r2]
.Lvdf_normal_count:
    trace_frame 10, r1, r3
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
    cbz     r3, .Lraw_jpeg
    movw    sb, #0x031E
    cmp     r3, sb
    beq     .Lraw_w2
    cmp.w   r3, #0x0320
    beq     .Lraw_w4
    sub.w   r3, r3, #0x50000
    subw    r3, r3, #0x0504
    cmp     r3, #1
    bls     .Lraw_w1_or_2
    cmp     r3, #0x6a
    beq     .Lraw_w4
    b       .Lraw_done                 /* unrecognized -> no RAW prune */

.Lraw_jpeg:
    ldr     r6, [r5, #OFF_RAW_HEADROOM]
    lsrs    r6, #16
    beq     .Lraw_done                 /* legacy plans skipped JPEG */
.Lraw_w1_or_2:
    add.w   sb, r3, #1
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
    ldr     r3, [r5, #OFF_RAW_HEADROOM]
    lsrs    r6, r3, #16
    beq     .Lraw_legacy_budget
    uxth    r3, r3                      /* weighted reservation from AP */
    cmp     r3, sb, lsl #1
    it      lo
    lsllo.w r3, sb, #1
    movs    r7, #0                     /* live pressure may release the last frame */
    mul     r6, sb, r6                  /* weighted menu frame cap */
    b       .Lraw_budget_ready
.Lraw_legacy_budget:
    cmp     r3, #3
    it      lo
    movlo   r3, #3
    mul     r3, sb, r3                 /* r3 = headroom_u */
.Lraw_budget_ready:

    /* Rule A: if pool_cap > headroom_u && q_count*weight > pool_cap - headroom_u, prune up to 4 */
    mov.w   r8, #0
    cmp     r0, r3
    bls     .Lraw_check_b
    subs    sl, r0, r3                 /* sl = max_q_weight */
    cmp     r6, #0
    it      ne
    cmpne   sl, r6
    it      hi
    movhi   sl, r6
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
    cmp     r1, #5
    blo     .Ls5_dispatch
    ldr     r2, [r0]
    ldr.w   r3, [r2, #FRAME_BBC_OFF]
    cmp     r3, #3
    bne     .Ls5_dispatch
    ldrb.w  r2, [r2, #FRAME_MODE_OFF]  /* mode 1 has main-sequence flag 1 and stock seq 6 */
    cmp     r2, #1
    bne     .Ls5_dispatch
    subs    r1, #1
    cmp     r1, #4
    beq     .Ls5_async_preview
.Ls5_dispatch:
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
    trace_step 16, sym_s5_48b57c      /* Stage_BranchForLvRead */
.Ls5_2:
    b.w     sym_s5_afc192
.Ls5_3:
    b.w     sym_s5_490bac
.Ls5_4:
    trace_step 18, sym_s5_48d444      /* Stage_WaitCallback_PreReviewBranch (0x4000) */
.Ls5_async_preview:
    b.w     sym_s5_afb1ec             /* AsyncLv takes back preview data before YC free */
.Ls5_5:
    b.w     sym_s5_48d324              /* Stage_PreReview_YC_Free */
.Ls5_6:
    trace_step 20, sym_s5_48cb50      /* Stage_WaitCallback_OpdBranch (0x8000) */
.Ls5_7:
    b.w     sym_s5_af9810
.Ls5_8:
    push    {r4, lr}
    mov     r4, r0
    ldr     r0, [r4]
    bl      cp_find_frame_token
    cmp     r0, #2
    beq     .Ls5_discard_startup
    mov     r0, r4
    pop     {r4, lr}
    trace_step 22, sym_s5_af97ba      /* Timeshift enqueue submission */
.Ls5_discard_startup:
    ldr     r0, [r4]
    movw    r1, #0x6718
    movs    r2, #0
    strb    r2, [r0, r1]              /* native discard, never selected for saving */
    mov     r0, r4
    bl      sym_frame_classify
    mov     r0, r4
    bl      sym_stage5_submit          /* stock Stage 5 -> Stage 6, retiring Stage 5 */
    cmp     r0, #3
    bne     .Ls5_discard_failed
    pop     {r4, pc}
.Ls5_discard_failed:
    movw    r1, #:lower16:STATE_BASE
    movt    r1, #:upper16:STATE_BASE
    ldr.w   r2, [r1, #OFF_HI_DROP_FAIL]
    adds    r2, #1
    str.w   r2, [r1, #OFF_HI_DROP_FAIL]
    /* Native submission may already have posted Stage 6 before failing to
     * post Stage 5 retirement. Leave any outstanding token for its owner. */
    movs    r0, #2
    pop     {r4, pc}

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
    cmp     r0, #0
    beq.w   .Llamp_stock
    ldr     r1, [r0, #0x20]            /* work_item->stage */
    cmp     r1, #4
    bne     .Llamp_stock
    ldr     r1, [r0]                   /* frame_obj */
    cmp     r1, #0
    beq.w   .Llamp_stock
    movw    r2, #FRAME_KIND_OFF        /* 0x66F0 == 2 */
    ldr     r3, [r1, r2]
    cmp     r3, #2
    bne     .Llamp_stock
    ldr.w   r3, [r1, #FRAME_BBC_OFF]
    cmp     r3, #0
    it      ne
    cmpne   r3, #3                     /* match the Stage 4 ownership guard */
    bne     .Llamp_stock
    movw    r2, #FRAME_FLAG_9F5_OFF    /* 0x9F5 == 0 */
    ldrb    r3, [r1, r2]
    cmp     r3, #0
    bne     .Llamp_stock
    movw    r2, #FRAME_FLAG_5C18_OFF   /* 0x5C18 == 0 */
    ldr     r3, [r1, r2]
    cmp     r3, #0
    bne     .Llamp_stock
    movw    r2, #FRAME_ERR_6184_OFF    /* (0x6184 & 0xBF) == 0 */
    ldr     r3, [r1, r2]
    tst     r3, #0xBF
    bne     .Llamp_stock
    movw    r2, #:lower16:G_FLAG_73_ADDR
    movt    r2, #:upper16:G_FLAG_73_ADDR
    ldrb    r3, [r2]
    tst     r3, #1
    bne     .Llamp_stock
    movw    r2, #FRAME_FLAG_6080_OFF
    ldr     r3, [r1, r2]
    ldr.w   r2, [r1, #FRAME_MODE_OFF]
    cmp     r2, #2
    bhi     .Llamp_stock
    cmp     r2, #0
    beq     .Llamp_check_uncommitted
    rsb     r2, r2, #2
    cmp     r3, r2
    bne     .Llamp_stock
    movw    r2, #:lower16:CAP_MGR_MODE_ADDR
    movt    r2, #:upper16:CAP_MGR_MODE_ADDR
    ldr     r3, [r2]
    cmp     r3, #0
    beq     .Llamp_try_hi_drop
    subs    r3, #3
    cmp     r3, #1
    bls     .Llamp_filter
    b       .Llamp_stock
.Llamp_check_uncommitted:
    cmp     r3, #0
    bne     .Llamp_stock
.Llamp_try_hi_drop:
    push    {r0, lr}
    bl      cp_hi_preview_active
    cmp     r0, #1
    pop     {r0, lr}
    bne     .Llamp_stock
.Llamp_filter:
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

/* Permit the private timeshift path only for the armed native drive.
 * No-op when the private G bit is off. Never intercept the stock stop entry. */
    .balign 4
    .global cp_drive_start_hook
    .thumb_func
cp_drive_start_hook:
    movw    r12, #:lower16:PRECAP_GATE_ADDR
    movt    r12, #:upper16:PRECAP_GATE_ADDR
    ldrb.w  r12, [r12]
    tst     r12, #0x10
    beq     .Lstart_stock
    push    {r0, r1, r2, r3, r12, lr}
    bl      cp_armed_drive
    cbnz    r0, .Lstart_check_result
    ldr     r1, [sp]
    cmp     r1, #13                   /* an older S1 start already sent to CP */
    bne     .Lstart_check_result
    movw    r1, #:lower16:STATE_BASE
    movt    r1, #:upper16:STATE_BASE
    ldr.w   r2, [r1, #OFF_S1_STATE]
    cmp     r2, #1
    bne     .Lstart_check_result
    ldr.w   r0, [r1, #OFF_DRAIN_DRIVE]
    movw    r1, #:lower16:DRIVE_TYPE_ADDR
    movt    r1, #:upper16:DRIVE_TYPE_ADDR
    ldr     r2, [r1]
    cmp     r2, #DRIVE_CONTINUOUS
    bne     .Lstart_reject_saved
    ldr     r2, [r1, #4]
    cbz     r2, .Lstart_check_result
    cmp     r2, #DRIVE_HI_PLUS
    beq     .Lstart_check_result
.Lstart_reject_saved:
    movs    r0, #0
.Lstart_check_result:
    cmp     r0, #0
    pop     {r0, r1, r2, r3, r12, lr}
    beq     .Lstart_blocked
.Lstart_stock:
    push    {r0-r3, r12, lr}
    mov     r2, r0
    mov.w   r0, #0
    mov.w   r1, #2
    bl      cp_trace_mark
    pop     {r0-r3, r12, lr}
    push    {r4, r5, r7, lr}
    add     r7, sp, #8
    b.w     sym_drive_start_resume
.Lstart_blocked:
    push    {r0-r3, r12, lr}
    mov     r2, r0
    mov.w   r0, #0
    mov.w   r1, #3
    bl      cp_trace_mark
    pop     {r0-r3, r12, lr}
    movs    r0, #0                    /* stock “no start” return */
    bx      lr

/* Frame setup may run before the AP worker can observe the new drive.
 * Preserve the incoming stock kind in r2 by feeding zero to the native
 * d37 test for a new frame outside the armed drive or supported frame modes.
 * Both drives can produce mode 1 in a native pre-capture session. Hi also
 * accepts mode 2 and identifies a mode-0 preview for Stage-4 discard only. */
    .balign 4
    .global cp_drive_kind_hook
    .thumb_func
cp_drive_kind_hook:
    ldrb.w  r0, [r5, #0xd37]
    cbz     r0, .Lkind_resume
    movw    r12, #:lower16:PRECAP_GATE_ADDR
    movt    r12, #:upper16:PRECAP_GATE_ADDR
    ldrb.w  r12, [r12]
    tst     r12, #0x10
    beq     .Lkind_resume
    push    {r0, r1, r2, r3, r12, lr}
    bl      cp_frame_drive
    ldr     r1, [sp, #4]
    cmp     r0, #0
    beq     .Lkind_restore_reject
    cmp     r1, #1
    beq     .Lkind_restore_accept
    cmp     r0, #ARMED_HI
    bne     .Lkind_restore_reject
    cmp     r1, #2
    beq     .Lkind_restore_accept
    cmp     r1, #0
    beq     .Lkind_restore_accept
.Lkind_restore_reject:
    pop     {r0, r1, r2, r3, r12, lr}
    b       .Lkind_regular
.Lkind_restore_accept:
    pop     {r0, r1, r2, r3, r12, lr}
    b       .Lkind_resume
.Lkind_regular:
    movs    r0, #0
.Lkind_resume:
    trace_frame 4, r4, r0
    b.w     sym_drive_kind_resume

/* Return the drive latch for a matching native drive, or zero. r0-r3 are scratch. */
    .thumb_func
cp_armed_drive:
    movw    r0, #:lower16:STATE_BASE
    movt    r0, #:upper16:STATE_BASE
    ldr.w   r2, [r0, #OFF_DRIVE_ACK]
    dmb     ish
    ldr.w   r3, [r0, #OFF_DRIVE_EPOCH]
    cmp     r2, r3
    bne     .Larmed_none
    ldr.w   r1, [r0, #OFF_ARMED_DRIVE]
    dmb     ish
    movw    r2, #:lower16:DRIVE_TYPE_ADDR
    movt    r2, #:upper16:DRIVE_TYPE_ADDR
    ldr     r3, [r2]
    cmp     r3, #DRIVE_CONTINUOUS
    bne     .Larmed_none
    ldr     r3, [r2, #4]
    cmp     r1, #1
    beq     .Larmed_hi_plus
    cmp     r1, #ARMED_HI
    bne     .Larmed_none
    cmp     r3, #DRIVE_HI
    b       .Larmed_match
.Larmed_hi_plus:
    cmp     r3, #DRIVE_HI_PLUS
.Larmed_match:
    bne     .Larmed_none
    mov     r0, r1
    bx      lr
.Larmed_none:
    movs    r0, #0
    bx      lr

/* An already-running native Timeshift session owns its in-flight frames.
 * The new-session hook and shutter hook both use cp_armed_drive directly. */
    .thumb_func
cp_frame_drive:
    push    {r7, lr}
    bl      cp_armed_drive
    cbnz    r0, .Lframe_drive_done
    movw    r1, #:lower16:STATE_BASE
    movt    r1, #:upper16:STATE_BASE
    ldr.w   r2, [r1, #OFF_S1_STATE]
    cmp     r2, #1
    beq     .Lframe_drive_old
    movw    r2, #:lower16:CTRL_SESSION_ADDR
    movt    r2, #:upper16:CTRL_SESSION_ADDR
    ldr     r2, [r2]
    cbz     r2, .Lframe_drive_done
.Lframe_drive_old:
    ldr.w   r0, [r1, #OFF_DRAIN_DRIVE]
.Lframe_drive_done:
    pop     {r7, pc}

    .thumb_func
cp_hi_preview_active:
    movw    r0, #:lower16:PRECAP_GATE_ADDR
    movt    r0, #:upper16:PRECAP_GATE_ADDR
    ldrb    r0, [r0]
    tst     r0, #0x10
    beq     .Larmed_none
    push    {r7, lr}
    bl      cp_frame_drive
    cmp     r0, #ARMED_HI
    ite     eq
    moveq   r0, #1
    movne   r0, #0
    pop     {r7, pc}

/* Stock 0x4008 handler, just before committing its new drive. Close admission
 * even if the drive changes back before the AP worker wakes. */
    .balign 4
    .global cp_drive_change_hook
    .thumb_func
cp_drive_change_hook:
    movw    r12, #:lower16:STATE_BASE
    movt    r12, #:upper16:STATE_BASE
    ldr.w   r3, [r12, #OFF_ARMED_DRIVE]
    cbz     r3, .Ldrive_changed_stock
    ldr.w   r3, [r5, #0x124]          /* current drive type */
    cmp     r3, r1
    bne     .Ldrive_invalidate
    ldr.w   r3, [r5, #0x128]          /* current drive speed */
    ldrb    r2, [r4, #9]
    cmp     r3, r2
    beq     .Ldrive_changed_stock
.Ldrive_invalidate:
    ldr.w   r3, [r12, #OFF_ARMED_DRIVE]
    cmp     r3, #ARMED_HI
    it      ls
    strls.w r3, [r12, #OFF_DRAIN_DRIVE]
    movs    r3, #3
    str.w   r3, [r12, #OFF_ARMED_DRIVE]
    ldr.w   r3, [r12, #OFF_DRIVE_EPOCH]
    adds    r3, #1
    str.w   r3, [r12, #OFF_DRIVE_EPOCH]
    dmb     ish
.Ldrive_changed_stock:
    ldrb.w  r0, [r0, #0x32]
    b.w     sym_drive_change_resume

/* Both stock S1 edges read G+F1 here. An already admitted half-press
 * keeps its release. A half-press begun during a change uses the stock
 * non-timeshift branch until its own release, even after AP rebinds. */
    .balign 4
    .global cp_shutter_switch_hook
    .thumb_func
cp_shutter_switch_hook:
    ldrb.w  r2, [sl, #0xf1]
    cmp     r8, #1
    bne     .Lshutter_resume
    push    {r0, r1, r3, r4, r12, lr}
    ldrb.w  r0, [sl, #0xf0]
    tst     r0, #0x10
    beq     .Lshutter_restore
    tst     r2, #1
    beq     .Lshutter_restore
    movw    r4, #:lower16:STATE_BASE
    movt    r4, #:upper16:STATE_BASE
    ldr.w   r0, [r4, #OFF_S1_STATE]
    cbz     r6, .Lshutter_release
    cbnz    r0, .Lshutter_use_latch
    push    {r2, r3}
    bl      cp_armed_drive
    pop     {r2, r3}
    cmp     r0, #0
    ite     ne
    movne   r0, #1
    moveq   r0, #2
    str.w   r0, [r4, #OFF_S1_STATE]
    dmb     ish
    b       .Lshutter_use_latch
.Lshutter_release:
    movs    r1, #0
    str.w   r1, [r4, #OFF_S1_STATE]
    dmb     ish
.Lshutter_use_latch:
    cmp     r0, #2
    it      eq
    biceq   r2, r2, #1
.Lshutter_restore:
    pop     {r0, r1, r3, r4, r12, lr}
.Lshutter_resume:
    push    {r0-r3, r12, lr}
    orr.w   r2, r2, r6, lsl #8
    orr.w   r2, r2, r8, lsl #16
    mov.w   r0, #0
    mov.w   r1, #1
    bl      cp_trace_mark
    pop     {r0-r3, r12, lr}
    b.w     sym_shutter_switch_resume

/* Find a frame token by immutable frame address and id. Return 0 for absent,
 * 1 for a regular preview or 2 for a discard. Never claim it here.
 * Caller's r4-r11 and stack are preserved. Stage 6 alone claims the token. */
    .thumb_func
cp_find_frame_token:
    push    {r4, r5}
    ldr.w   r4, [r0, #FRAME_ID_OFF]
    movw    r1, #:lower16:TOKEN_RING_BASE
    movt    r1, #:upper16:TOKEN_RING_BASE
    movs    r5, #TOKEN_SLOTS
    dmb     ish
.Lfind_token:
    ldrexd  r2, r3, [r1]
    clrex
    bic     r12, r2, #TOKEN_DROP_TAG
    cmp     r12, r0
    bne     .Lfind_next
    cmp     r3, r4
    beq     .Lfind_hit
.Lfind_next:
    adds    r1, #8
    subs    r5, #1
    bne     .Lfind_token
    movs    r0, #0
    pop     {r4, r5}
    bx      lr
.Lfind_hit:
    and     r0, r2, #TOKEN_DROP_TAG
    adds    r0, #1
    pop     {r4, r5}
    bx      lr

/* Only a tracked frame uses the Timeshift class logic. The stock branch
 * handles errors and chooses discard, first saved, or subsequent saved. */
    .balign 4
    .global cp_timeshift_class_hook
    .thumb_func
cp_timeshift_class_hook:
    push    {r4, r5, r7, lr}
    add     r7, sp, #8
    mov     r4, r0
    cbz     r4, .Lclass_stock
    bl      cp_find_frame_token
    cbz     r0, .Lclass_stock
    cmp     r0, #2
    beq     .Lclass_drop
    b.w     sym_class_timeshift
.Lclass_drop:
    movs    r0, #6                    /* stock Stage 6 nonselected RAW cleanup */
    pop     {r4, r5, r7, pc}
.Lclass_stock:
    mov     r0, r4
    b.w     sym_class_resume

/* Keep the frame ID across submission: the native step can retire its work
 * item before returning, so the return marker must not follow its pointer. */
    .thumb_func
cp_trace_step:
    push    {r4-r8, lr}
    mov     r5, r1
    mov     r6, r2
    ldr     r7, [r0]
    mov     r8, r7
    cbz     r7, 1f
    ldr.w   r8, [r7, #FRAME_ID_OFF]
1:
    push    {r0-r3}
    mov     r0, r7
    mov.w   r2, #0
    bl      cp_trace_mark
    pop     {r0-r3}
    ldr     r1, [sp, #24]
    ldr     r2, [sp, #28]
    blx     r6
    push    {r0-r3}
    mov     r2, r0
    mov     r0, r8
    add.w   r1, r5, #0x81
    bl      cp_trace_mark
    pop     {r0-r3}
    pop     {r4-r8, lr}
    add     sp, #8
    bx      lr

/* r0: frame or zero; r1: phase; r2: phase-specific detail. No target calls.
 * The enabled path preserves caller flags and the frame is never modified. */
    .thumb_func
cp_trace_mark:
    mrs     r3, apsr
    push    {r4-r7}
    movw    r5, #:lower16:TRACE_CONTROL
    movt    r5, #:upper16:TRACE_CONTROL
    ldr     r4, [r5]
    cbz     r4, .Ltrace_done
.Ltrace_reserve:
    ldrex   r4, [r5]
    lsrs    r6, r4, #16
    beq     .Ltrace_skip
    uxth    r6, r4
    cmp     r6, #TRACE_CAPACITY
    bhs     .Ltrace_skip
    adds    r4, #1
    strex   r7, r4, [r5]
    cbnz    r7, .Ltrace_retry
    movw    r5, #:lower16:TRACE_RECORDS
    movt    r5, #:upper16:TRACE_RECORDS
    add.w   r5, r5, r6, lsl #4
    movs    r6, #0
    tst     r1, #0x80
    bne     .Ltrace_saved_id
    cbz     r0, .Ltrace_store
    bic.w   r0, r0, #TOKEN_DROP_TAG
    ldr.w   r6, [r0, #FRAME_ID_OFF]
    ldrb.w  r7, [r0, #FRAME_MODE_OFF]
    orr.w   r1, r1, r7, lsl #8
    movw    r7, #FRAME_KIND_OFF
    ldrb    r7, [r0, r7]
    orr.w   r1, r1, r7, lsl #16
    b       .Ltrace_store
.Ltrace_saved_id:
    mov     r6, r0
.Ltrace_store:
    str     r1, [r5, #4]
    str     r6, [r5, #8]
    str     r2, [r5, #12]
    dmb     sy
    str     r4, [r5]
    b       .Ltrace_done
.Ltrace_retry:
    b       .Ltrace_reserve
.Ltrace_skip:
    clrex
.Ltrace_done:
    pop     {r4-r7}
    msr     APSR_nzcvq, r3
    bx      lr

    .section .text.count, "ax", %progbits

/* AP aborts (cont_count_proc_normal, line 1030) when a count 0x1007 arrives and
 * no burst waits for one. The next three hooks keep one CAPTURE_START per count.
 *
 * COMPLETE of a cancelled frame, stock `cmp r1, #2; blo`: the frame count never
 * drops below 1. A half-press that saves nothing then reports one photo. Let a
 * pre-capture frame take it to 0, as the stock path does for a discarded frame.
 * Keep the stock limit while a start waits for its count.
 * Live: r0 (&count), r1 (count), r5 (frame). */
    .global cp_cancel_count_hook
    .thumb_func
cp_cancel_count_hook:
    movw    r2, #FRAME_KIND_OFF
    ldr     r2, [r5, r2]
    cmp     r2, #2
    bne     .Lcancel_stock
    ldr     r2, .Lstart_open_addr
    ldr     r2, [r2]
    cbnz    r2, .Lcancel_stock
    cbz     r1, .Lcancel_keep
.Lcancel_sub:
    b.w     sym_cancel_sub
.Lcancel_stock:
    cmp     r1, #2
    bhs     .Lcancel_sub
.Lcancel_keep:
    b.w     sym_cancel_keep

/* CAPTURE_START step, stock `bl` of the sender. The queue marks a first saved frame
 * after every full press, but one count covers the whole sequence. Send no second
 * start before that count. A failed send returns nonzero and the step runs again.
 * Live: r0 (packet), r1 (size), r4 (frame), r5 (0, reloaded after the call). */
    .global cp_start_once_hook
    .thumb_func
cp_start_once_hook:
    movw    r2, #FRAME_KIND_OFF
    ldr     r2, [r4, r2]
    cmp     r2, #2
    bne     .Lstart_send
    ldr     r5, .Lstart_open_addr
    ldr     r2, [r5]
    ldr     r3, [r0, #4]                /* packet sequence id */
    cmp     r2, r3
    beq     .Lstart_skip
    str     r3, [r5]
.Lstart_send:
    bl      sym_send_count
    cbz     r0, .Lstart_done
    cbz     r5, .Lstart_done
    movs    r2, #0
    str     r2, [r5]
.Lstart_done:
    b.w     sym_start_sent
.Lstart_skip:
    movs    r0, #0
    b       .Lstart_done

/* Count sender, on the path that builds the 0x1007 packet. Live: r1, r6, r9. */
    .global cp_count_sent_hook
    .thumb_func
cp_count_sent_hook:
    ldr     r0, .Lstart_open_addr
    movs    r2, #0
    str     r2, [r0]
    movw    r0, #0x1007
    b.w     sym_count_resume
    .balign 4
.Lstart_open_addr:
    .word   STATE_BASE + OFF_START_OPEN_SEQ

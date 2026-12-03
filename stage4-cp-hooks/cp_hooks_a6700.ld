/*
 * Linker script for Sony ILCE-6700 (Ver.2.00) Stage 4 Pre-Capture CP RAM Hooks.
 * Places code in natively executable .text (r3=0xf, XN=0) at 0x00551200..0x00551543
 * (unused interactive UART debug shell 'bk x/y/z' handlers, 0 external BL/MOVW callers;
 *  restored byte-for-byte to stock on Unhook CP RAM and on cold reboot).
 * All stock firmware targets carry bit 0 = 1 (Thumb mode) for exact BL/B.W relocations.
 */

PROVIDE(sym_stage5_resume       = 0x004761B6 | 1);
PROVIDE(sym_stage5_seq9         = 0x004761C2 | 1);
PROVIDE(sym_trace_stage_seq     = 0x00AFE360 | 1);
PROVIDE(sym_debug_stage_rec     = 0x0049AEB8 | 1);
PROVIDE(sym_s5_48f9b4           = 0x0048F9B4 | 1);
PROVIDE(sym_s5_48b57c           = 0x0048B57C | 1);
PROVIDE(sym_s5_afc192           = 0x00AFC192 | 1);
PROVIDE(sym_s5_490bac           = 0x00490BAC | 1);
PROVIDE(sym_s5_48d444           = 0x0048D444 | 1);
PROVIDE(sym_s5_48d324           = 0x0048D324 | 1);
PROVIDE(sym_s5_48cb50           = 0x0048CB50 | 1);
PROVIDE(sym_s5_af9810           = 0x00AF9810 | 1);
PROVIDE(sym_s5_af97ba           = 0x00AF97BA | 1);
PROVIDE(sym_device_state_getter = 0x006D0B72 | 1);
PROVIDE(sym_vdf_resume          = 0x00AF98CE | 1);
PROVIDE(sym_vdf_job_resume      = 0x00AF98D4 | 1);
PROVIDE(sym_vdf_epilogue        = 0x00AF98FE | 1);
PROVIDE(sym_lamp_resume         = 0x00AFAE48 | 1);
PROVIDE(sym_ts_check_no_need    = 0x0046EB3C | 1);
PROVIDE(sym_ts_deque            = 0x0046EC58 | 1);
PROVIDE(sym_rx_release          = 0x0055928C | 1);
PROVIDE(sym_send_count          = 0x00B038F6 | 1);
PROVIDE(sym_send_frame          = 0x00AFAFD8 | 1);
PROVIDE(sym_post_event          = 0x00AC5FC4 | 1);
PROVIDE(sym_gate_join           = 0x0046B2F8 | 1);

SECTIONS {
    . = 0x00551200;
    .text : {
        *(.text.hooks)
        *(.text*)
    }
    /DISCARD/ : {
        *(.ARM.attributes)
        *(.comment)
        *(.note*)
    }
}

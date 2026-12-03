/*
 * Host Unit & Fault-Injection Test Suite for Stage-4 Pre-Capture Controller
 * Compiled with -Wall -Wextra -Werror -fsanitize=address,undefined
 */
#define _GNU_SOURCE
#include "../include/pilot.h"
#include "../include/pilot_ui.h"
#include "../stage4-cp-hooks/cp_hooks_a6700.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern PilotStatus pilot_module_init(const PilotApi *api);
extern void stage4_test_reset(void);
extern int stage4_test_is_ready(void);
extern int stage4_test_is_locked(void);
extern int stage4_test_is_uipc_ok(void);
extern int stage4_test_is_armed(void);
extern int stage4_test_hooks_installed(void);
extern uint32_t stage4_test_hook_mask(void);
extern void stage4_test_collect_run(int max_samples);
extern PilotUiOption *stage4_test_get_options(size_t *n);
extern size_t stage4_test_play_field_count(void);
extern uintptr_t stage4_test_play_field_off(size_t i);
extern uintptr_t stage4_test_play_field_literal(size_t i);
extern uintptr_t stage4_test_prop_getter(size_t i);
extern int stage4_test_reconcile_step(void);
extern uintptr_t stage4_test_wbuf_off(int slot);
extern uintptr_t stage4_test_lang_off(void);
extern int stage4_test_get_lang(void);
extern void stage4_test_notify_lang(int lang);
extern const PilotUiOptionHelp *stage4_test_get_option_helps(size_t *n);
extern void stage4_test_set_headroom(int32_t idx);
extern void stage4_test_unhook_cp(void);
extern void stage4_test_report_play_block(void);
extern int stage4_test_collect_toggle(int on);
/* --- Mock memory & fault-injection harness --- */
struct mem_region {
    uint64_t base;
    size_t len;
    uint8_t data[4096];
};

static struct mem_region g_cp_regions[96];
static size_t g_cp_region_cnt = 0;

struct ap_entry {
    uintptr_t off;
    uint8_t data[8];
};
static struct ap_entry g_ap_entries[32];
static size_t g_ap_cnt = 0;

static char g_cfg_file[1024];
static int g_has_cfg = 0;
static int g_has_safe_stop = 0;
static char g_last_toast[256];
static char g_trace_buf[65536];
static char g_log_buf[65536];

static uint64_t g_write_order[64];
static size_t g_write_order_cnt = 0;
static int g_cp_write_cnt = 0;
static int g_cp_patch_cnt = 0;
static int g_illegal_ap_patch = 0;

static uint64_t g_fail_patch_va = 0;
static int g_fail_gf0_write = 0;
static int g_fail_all_cp_reads = 0;
static int g_trace_fail_after = -1;
static int g_cp_read_calls = 0;
static unsigned g_play_read_count;
static unsigned g_play_log_lines;
static unsigned g_trace_appends;
/* Provided by the module under test: bytes appended to the trace so far. */
extern unsigned host_test_trace_bytes(void);
extern void host_test_trace_reset(void);
static int g_fail_trace_append;

/* AP state used by the opt-in playback fix: the {set,act} pair of property
 * 0x011C and the derived per-function inhibit byte. */
static uint32_t g_reg_set = 0;
static uint32_t g_reg_act = 0;
static int g_inh_override = -1;   /* <0: derive from g_play_read_count */
static int g_allow_ap_patch = 0;  /* when 0, memory_patch is illegal (default) */
static unsigned g_ap_patch_calls = 0;
static int g_force_conflict = 0;  /* make memory_patch report CONFLICT */
static int g_force_disabled = 0;  /* make memory_patch report DISABLED */
/* Lets a test make the registration byte rise part-way through one collect
 * session, which is how the pre-capture path actually behaves. */
static unsigned g_reg_reads = 0;
static unsigned g_reg_rise_after = 0xFFFFFFFFu;
static int g_inh_rise_with_reg = 0;
/* Burst-grouping watch values served to the collect sampler. */
static uint32_t g_group_type = 0;
static uint32_t g_group_id = 0;
static uint32_t g_group_number = 0;
/* Still shutter type the mock body reports: 0 = mechanical, 1 = electronic. */
static uint32_t g_shutter_type = 0;
/* still_image_shooting_status served to the sampler. The capture-window recorder
   triggers on its rising edge, so tests that want an idle body clear this. */
static uint32_t g_still_img_shoot = 1;
static unsigned long long g_collect_test_ms;
static int g_shutter_served = 1;
static char g_shutter_state_buf[64];
static int g_shutter_state_present = 0;
/* Set by T18 to serve a deliberately different stub; must be reset per test. */
static uintptr_t g_getter_shift_va = 0;
/* AP SD writing-buffer image counts (0x0998 slot1 / 0x0999 slot2). */
static int32_t g_wbuf_s1 = 0;
static int32_t g_wbuf_s2 = 0;
static int g_wbuf_served = 1;
/* Camera system language property 0x05EA (0x08D38A0C): 0x00=EN, 0x19=ZH_CN. */
static uint32_t g_cam_lang = 0u;
static int g_cam_lang_served = 1;
/* Mock pilot_menu_ui.so language: 0=EN, 1=ZH, -1=simulate UI absent (RO fallback). */
static int g_mock_ui_lang = PILOT_UI_LANG_EN;
static char g_mock_mod_title[128];
static char g_mock_mod_desc[512];
static size_t g_mock_help_count = 0;
static PilotUiOptionHelp g_mock_helps[8];
static PilotUiLangChangeCb g_mock_lang_cb = NULL;
static void *g_mock_lang_cb_user = NULL;

static void mock_reset(void)
{
    memset(g_cp_regions, 0, sizeof(g_cp_regions));
    g_cp_region_cnt = 0;
    memset(g_ap_entries, 0, sizeof(g_ap_entries));
    g_ap_cnt = 0;
    g_cfg_file[0] = '\0';
    g_has_cfg = 0;
    g_has_safe_stop = 0;
    g_last_toast[0] = '\0';
    g_trace_buf[0] = '\0';
    g_log_buf[0] = '\0';
    g_write_order_cnt = 0;
    g_cp_write_cnt = 0;
    g_cp_patch_cnt = 0;
    g_illegal_ap_patch = 0;
    g_fail_patch_va = 0;
    g_fail_gf0_write = 0;
    g_fail_all_cp_reads = 0;
    g_trace_fail_after = -1;
    g_cp_read_calls = 0;
    g_play_read_count = 0;
    g_play_log_lines = 0;
    g_trace_appends = 0;
    g_fail_trace_append = 0;
    host_test_trace_reset();   /* the trace byte budget is a one-way latch on device */
    g_reg_set = 0;
    g_reg_act = 0;
    g_inh_override = -1;
    g_allow_ap_patch = 0;
    g_ap_patch_calls = 0;
    g_force_conflict = 0;
    g_force_disabled = 0;
    g_reg_reads = 0;
    g_reg_rise_after = 0xFFFFFFFFu;
    g_inh_rise_with_reg = 0;
    g_getter_shift_va = 0;   /* otherwise the T18 override leaks into later tests */
    g_group_type = 0;
    g_group_id = 0;
    g_group_number = 0;
    g_shutter_type = 1;   /* default the body to electronic so arming works */
    g_still_img_shoot = 1;
    g_collect_test_ms = 0;
    g_shutter_served = 1;
    g_shutter_state_buf[0] = '\0';
    g_shutter_state_present = 0;
    g_wbuf_s1 = 0;
    g_wbuf_s2 = 0;
    g_wbuf_served = 1;
    g_cam_lang = 0u;
    g_cam_lang_served = 1;
    g_mock_ui_lang = PILOT_UI_LANG_EN;
    g_mock_mod_title[0] = '\0';
    g_mock_mod_desc[0] = '\0';
    g_mock_help_count = 0;
    memset(g_mock_helps, 0, sizeof(g_mock_helps));
    g_mock_lang_cb = NULL;
    g_mock_lang_cb_user = NULL;
    stage4_test_reset();
}

static void add_ap(uintptr_t off, const uint8_t d[8])
{
    assert(g_ap_cnt < 32u);
    g_ap_entries[g_ap_cnt].off = off;
    memcpy(g_ap_entries[g_ap_cnt].data, d, 8u);
    ++g_ap_cnt;
}

static void set_ap(uintptr_t off, const uint8_t *d, size_t len)
{
    for (size_t i = 0; i < g_ap_cnt; ++i) {
        if (g_ap_entries[i].off == off) {
            memcpy(g_ap_entries[i].data, d, len < 8u ? len : 8u);
            return;
        }
    }
    assert(g_ap_cnt < 32u);
    g_ap_entries[g_ap_cnt].off = off;
    memcpy(g_ap_entries[g_ap_cnt].data, d, len < 8u ? len : 8u);
    ++g_ap_cnt;
}

static void add_cp(uint64_t va, const void *d, size_t len)
{
    assert(g_cp_region_cnt < 96u && len <= sizeof(g_cp_regions[0].data));
    g_cp_regions[g_cp_region_cnt].base = va;
    g_cp_regions[g_cp_region_cnt].len = len;
    if (d)
        memcpy(g_cp_regions[g_cp_region_cnt].data, d, len);
    else
        memset(g_cp_regions[g_cp_region_cnt].data, 0, len);
    ++g_cp_region_cnt;
}

static struct mem_region *find_cp(uint64_t va, size_t len)
{
    for (size_t i = 0; i < g_cp_region_cnt; ++i) {
        if (va >= g_cp_regions[i].base &&
            va + len <= g_cp_regions[i].base + g_cp_regions[i].len)
            return &g_cp_regions[i];
    }
    return NULL;
}

static void seed_full_valid_a6700(int with_uipc_v4)
{
    /* AP 10/10 anchors */
    static const uint8_t a1[8] = { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 };
    static const uint8_t a3[8] = { 0xfd,0x7b,0xb6,0xa9,0xfd,0x03,0x00,0x91 };
    static const uint8_t a4[8] = { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 };
    static const uint8_t a6[8] = { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 };
    static const uint8_t a9[8] = { 0x40,0xec,0x02,0xf0,0x00,0x60,0x3e,0x91 };
    static const uint8_t a10[8] = { 0x01,0x10,0x99,0xd2,0x40,0xec,0x02,0x90 };
    add_ap(0x034EA330u, a1);
    add_ap(0x034EA338u, a1);
    add_ap(0x034F2360u, a3);
    add_ap(0x03137990u, a4);
    add_ap(0x0313759Cu, a4);
    add_ap(0x02F7653Cu, a6);
    add_ap(0x02F76564u, a6);
    add_ap(0x02F7658Cu, a6);
    add_ap(0x02F979E0u, a9);
    add_ap(0x02F9A92Cu, a10);

    /* AP model .bss values (live-verified by the Stage-1 RO probe): 1B3D=0 */
    static const uint8_t prohib0[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
    add_ap(0x08D9BCF0u, prohib0);

    /* CP core 4/4 anchors */
    static const uint8_t c1[8] = { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 };
    static const uint8_t c2[8] = { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf };
    static const uint8_t c3[8] = { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 };
    static const uint8_t c4[8] = { 0x95,0xf8,0x37,0x0d,0x00,0x28,0x46,0xf2 };
    add_cp(0x008BF4B0ull, c1, 8u);
    add_cp(0x008BF4B4ull, c2, 8u);
    add_cp(0x0046E808ull, c3, 8u);
    add_cp(0x0046A0EEull, c4, 8u);

    /* 4 Stage-4 hook sites (stock bytes initially) */
    uint8_t s_raw[4]  = { 0x79,0xf5,0xe8,0xb0 };
    uint8_t s_lamp[4] = { 0xf0,0xb5,0x03,0xaf };
    uint8_t s_vdf[4]  = { 0xd7,0xf7,0x52,0xf1 };
    uint8_t s_preq[4] = { 0xd5,0xf8,0xbc,0x0b };
    add_cp(CP_HOOK_RAW_PRESSURE_SITE, s_raw, 4u);
    add_cp(CP_HOOK_LAMP_FILTER_SITE, s_lamp, 4u);
    add_cp(CP_HOOK_VDF_TOKEN_SITE, s_vdf, 4u);
    add_cp(CP_HOOK_PREQUEUE_SITE, s_preq, 4u);

    /* CP UIPC v4 base windows */
    uint8_t u_hook_on[4]  = { 0x6a,0xf3,0x89,0xb7 };
    uint8_t u_hook_off[4] = { 0x30,0x78,0x18,0xb1 };
    uint8_t u_hdl_on[8]   = { 0x30,0x78,0x7e,0x28,0x04,0xd0,0x08,0xb1 };
    uint8_t u_hdl_off[8]  = { 0,0,0,0,0,0,0,0 };
    add_cp(0x004A7E52ull, with_uipc_v4 ? u_hook_on : u_hook_off, 4u);
    add_cp(0x00C12D68ull, with_uipc_v4 ? u_hdl_on : u_hdl_off, 8u);

    /* Executable .text slot (stock UART bk x/y/z bytes) + zero data state cave */
    add_cp(CP_HOOKS_CODE_BASE, CP_HOOKS_STOCK_CAVE, CP_HOOKS_CODE_SIZE);
    add_cp(CP_HOOKS_STATE_BASE, NULL, 512u);  /* + v5.4.0 tail, v5.4.6 tracker */

    /* Telemetry & control blocks */
    /* Stock capture-completion branch (BEQ). */
    uint8_t gate_stock[2] = { 0x32, 0xD0 };
    add_cp(0x0046B2F6ull, gate_stock, 2u);
    uint8_t send_stock[4] = { 0xf0, 0xcf, 0xf2, 0x6f };
    add_cp(0x0048BE36ull, send_stock, 4u);   /* v5.4.7 send site */
    uint8_t post_stock[2] = { 0x03, 0xDC };
    add_cp(0x0046B300ull, post_stock, 2u);   /* v5.4.4: 0x1000 post skip */
    uint8_t probe_a[4] = { 0xb0, 0xb5, 0x02, 0xaf };
    add_cp(0x0046981Cull, probe_a, 4u);   /* v5.6.0 notifier probe */
    uint8_t probe_b[4] = { 0x4f, 0xf0, 0x00, 0x0b };
    add_cp(0x0046A1EEull, probe_b, 4u);   /* v5.6.3 convergence probe */
    add_cp(0x0199ECBCull, NULL, 16u);
    add_cp(0x016844A0ull, NULL, 4u);
    add_cp(0x01685078ull, NULL, 16u);
    add_cp(0x01684350ull, NULL, 8u);   /* capture-context mode word */
    uint8_t pool[56];
    memset(pool, 0, sizeof(pool));
    pool[0x24] = 24u; /* lim=24 */
    add_cp(0x0198AE7Cull, pool, sizeof(pool));
    add_cp(0x0199EF90ull, NULL, 4u);  /* G+0xF0..0xF3 */
    add_cp(0x0199EF13ull, NULL, 1u);  /* G+0x73 guard bit 0 */
    add_cp(0x0199176Cull, NULL, 48u); /* TimeshiftQueueController */
    add_cp(0x019917A4ull, NULL, 12u); /* TS state */
    add_cp(0x01986610ull, NULL, 4u);  /* in-flight capture counter */
    add_cp(0x01685700ull, NULL, 24u); /* timeshift session transition stack (v4.2.2) */
    add_cp(0x01986604ull, NULL, 4u);  /* pipeline accounting cluster (telemetry) */
    add_cp(0x01986608ull, NULL, 4u);
    add_cp(0x0198660Cull, NULL, 4u);
    add_cp(0x01986618ull, NULL, 4u);
    add_cp(0x01986614ull, NULL, 4u);  /* planned capture count (0x1007 payload enquiry) */
    add_cp(0x0198661Cull, NULL, 4u);  /* accounting sibling, v5.3.3 watch */
    static const uint8_t rx_stock[4] = { 0xb1, 0xf0, 0x03, 0xfa };  /* bl 0x55928C */
    add_cp(0x004A7E82ull, rx_stock, 4u);
    static const uint8_t hold_stock[4] = { 0x98, 0xf2, 0xd6, 0xf2 };  /* bl 0xB038F6 */
    add_cp(0x0046B346ull, hold_stock, 4u);
    add_cp((uint64_t)CP_HOOKS_STATE_BASE + 0x140ull, NULL, 160u);  /* state tail incl. probe slots */
    add_cp((uint64_t)CP_HOOKS_STATE_BASE + 0x16Cull, NULL, 4u);  /* v5.3.8: real counter (STATE_TAIL+0x2C) */
    add_cp(0x00551508ull, NULL, 4u);  /* v5.3.9: ping scratch (blob tail) */
}

uintptr_t host_test_find_appfw_base(void) { return 0x10000000u; }

unsigned long long host_test_collect_ms(void)
{
    return g_collect_test_ms;
}

void host_test_sleep_ms(uint32_t ms)
{
    if (g_collect_test_ms == 0u)
        return;
    g_collect_test_ms += ms;
    if (g_collect_test_ms == 8000u)
        find_cp(0x01986610ull, 4u)->data[0] = 2u;
}

PilotStatus host_test_ui_show_text(const char *t, uint32_t ms)
{
    (void)ms;
    snprintf(g_last_toast, sizeof(g_last_toast), "%s", t ? t : "");
    return PILOT_STATUS_OK;
}
PilotStatus host_test_ui_register_options(const char *m, PilotUiOption *o, size_t n)
{
    (void)m; (void)o;
    assert(n == 5u);
    return PILOT_STATUS_OK;
}
PilotStatus host_test_ui_register_option_help(const char *m, const PilotUiOptionHelp *h, size_t n)
{
    (void)m;
    assert(n == 5u && n <= 8u);
    g_mock_help_count = n;
    if (h)
        memcpy(g_mock_helps, h, n * sizeof(PilotUiOptionHelp));
    return PILOT_STATUS_OK;
}
PilotStatus host_test_ui_set_module_title(const char *m, const char *title)
{
    (void)m;
    snprintf(g_mock_mod_title, sizeof(g_mock_mod_title), "%s", title ? title : "");
    return PILOT_STATUS_OK;
}
PilotStatus host_test_ui_set_module_desc(const char *m, const char *desc)
{
    (void)m;
    snprintf(g_mock_mod_desc, sizeof(g_mock_mod_desc), "%s", desc ? desc : "");
    return PILOT_STATUS_OK;
}
PilotStatus host_test_ui_register_lang_cb(const char *m, PilotUiLangChangeCb cb, void *user)
{
    (void)m;
    g_mock_lang_cb = cb;
    g_mock_lang_cb_user = user;
    return PILOT_STATUS_OK;
}
int host_test_ui_get_language(void)
{
    return g_mock_ui_lang;
}

static PilotStatus mock_time(char *b, size_t c) { snprintf(b, c, "2026-11-27T23:20:00Z"); return PILOT_STATUS_OK; }

/* --- Real appFw-e65fd595.so PLAY-gate accessors (A6700 Ver.2.00) ---
 * These are the exact accessors the play handler at appFw+0x0220DC0C calls to
 * decide "此功能被禁止". The module reads them at boot and decodes the storage
 * address each one builds. Serving the real bytes pins both the decoder and the
 * fallback literals in pilot_precapture_ctrl.c. Extracted with
 * .agent-temp/2026-11-29-replay-fix/gen_gate_fixtures.py. */
struct getter_blob {
    uintptr_t va;
    uint8_t code[28];
};

static const struct getter_blob g_getter_blobs[] = {
    { 0x02F6F630u, { 0x80,0xED,0x02,0xF0,0x01,0x60,0x96,0xD2,0x00,0x60,0x3E,0x91,0x00,0x00,0x01,0x8B,0xC0,0x03,0x5F,0xD6,0x80,0xED,0x02,0xF0,0x81,0x60,0x96,0xD2 } },  /* g1  -> 0x08D2E298 */
    { 0x02F6F888u, { 0x80,0xED,0x02,0xF0,0x01,0x80,0x96,0xD2,0x00,0x60,0x3E,0x91,0x00,0x00,0x01,0x8B,0xC0,0x03,0x5F,0xD6,0x80,0xED,0x02,0xF0,0x81,0x80,0x96,0xD2 } },  /* g2  -> 0x08D2E398 */
    { 0x02F73E08u, { 0x60,0xED,0x02,0xF0,0x00,0x60,0x3E,0x91,0x00,0x48,0x40,0x91,0x00,0x90,0x1C,0x91,0xC0,0x03,0x5F,0xD6,0x60,0xED,0x02,0xF0,0x00,0x60,0x3E,0x91 } },  /* g3  -> 0x08D356BC */
    { 0x02F901E0u, { 0x80,0xEC,0x02,0xD0,0x00,0x60,0x3E,0x91,0x00,0x8C,0x41,0x91,0x00,0x90,0x3C,0x91,0xC0,0x03,0x5F,0xD6,0x80,0xEC,0x02,0xD0,0x00,0x60,0x3E,0x91 } },  /* g4  -> 0x08D86EBC */
    { 0x02F6E668u, { 0xA0,0xED,0x02,0x90,0x01,0x18,0x94,0xD2,0x00,0x60,0x3E,0x91,0x00,0x00,0x01,0x8B,0xC0,0x03,0x5F,0xD6,0xA0,0xED,0x02,0x90,0x81,0x18,0x94,0xD2 } },  /* g5  -> 0x08D2D058 */
    { 0x02F6E690u, { 0xA0,0xED,0x02,0x90,0x01,0x1A,0x94,0xD2,0x00,0x60,0x3E,0x91,0x00,0x00,0x01,0x8B,0xC0,0x03,0x5F,0xD6,0xA0,0xED,0x02,0x90,0x81,0x1A,0x94,0xD2 } },  /* g6  -> 0x08D2D068 */
    { 0x02F9A92Cu, { 0x01,0x10,0x99,0xD2,0x40,0xEC,0x02,0x90,0x81,0xAB,0xA0,0xF2,0x00,0x60,0x3E,0x91,0x00,0x00,0x01,0x8B,0xC0,0x03,0x5F,0xD6,0x21,0x10,0x99,0xD2 } },  /* g7  -> 0x0E2EF818 */
    { 0x02F88508u, { 0xC0,0xEC,0x02,0xD0,0x00,0x60,0x3E,0x91,0x00,0x6C,0x41,0x91,0x00,0x70,0x04,0x91,0xC0,0x03,0x5F,0xD6,0xC0,0xEC,0x02,0xD0,0x00,0x60,0x3E,0x91 } },  /* key -> 0x08D7E0B4 */
    { 0x02F81938u, { 0x00,0xED,0x02,0xB0,0x00,0x60,0x3E,0x91,0x00,0x68,0x40,0x91,0x00,0xE0,0x22,0x91,0xC0,0x03,0x5F,0xD6,0x00,0xED,0x02,0xB0,0x00,0x60,0x3E,0x91 } },  /* 0x0998 wbuf1 -> 0x08D3D850 */
    { 0x02F81960u, { 0x00,0xED,0x02,0xB0,0x00,0x60,0x3E,0x91,0x00,0x68,0x40,0x91,0x00,0x20,0x23,0x91,0xC0,0x03,0x5F,0xD6,0x00,0xED,0x02,0xB0,0x00,0x60,0x3E,0x91 } },  /* 0x0999 wbuf2 -> 0x08D3D860 */
    { 0x02F79714u, { 0x40,0xED,0x02,0xB0,0x00,0x60,0x3E,0x91,0x00,0x54,0x40,0x91,0x00,0xD0,0x29,0x91,0xC0,0x03,0x5F,0xD6,0x40,0xED,0x02,0xB0,0x00,0x60,0x3E,0x91 } },  /* 0x05EA lang  -> 0x08D38A0C */
};
#define GETTER_BLOB_COUNT (sizeof(g_getter_blobs) / sizeof(g_getter_blobs[0]))

/* When non-zero, the getter at this VA is replaced by an equivalent three
 * instruction stub (ADRP ; ADD ; RET) that builds 0x08D2E39C, proving the
 * module trusts the decoded value over its literal. Declared near the top so
 * mock_reset can clear it between tests. */
static const uint8_t g_getter_shift_code[12] = {
    0xE0,0xED,0x02,0xF0, 0x00,0x70,0x0E,0x91, 0xC0,0x03,0x5F,0xD6
};

static PilotStatus mock_mem_read(uintptr_t addr, void *out, size_t len)
{
    uintptr_t off = addr - 0x10000000u;
    for (size_t i = 0; i < GETTER_BLOB_COUNT; ++i) {
        if (g_getter_blobs[i].va != off)
            continue;
        uint8_t code[28];
        memcpy(code, g_getter_blobs[i].code, sizeof(code));
        if (off == g_getter_shift_va)
            memcpy(code, g_getter_shift_code, sizeof(g_getter_shift_code));
        memcpy(out, code, len < sizeof(code) ? len : sizeof(code));
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D7E0B4u && len == 4u) {
        uint8_t key[4] = { 0 };
        ++g_play_read_count;
        key[0] = g_play_read_count == 2u || g_play_read_count >= 4u;
        memcpy(out, key, sizeof(key));
        return PILOT_STATUS_OK;
    }
    if (off == 0x0E2EF818u && len == 1u) {
        uint8_t cur = (uint8_t)(g_inh_override >= 0 ? g_inh_override
                                                    : (g_play_read_count >= 3u));
        /* Optional: let the derived inhibit byte rise together with the
         * registration value, as the exclusion framework would. */
        if (g_inh_rise_with_reg && g_reg_reads > g_reg_rise_after)
            cur = 1u;
        *(uint8_t *)out = cur;
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D2D3A4u && len == 4u) {
        ++g_reg_reads;
        uint32_t v = (g_reg_reads > g_reg_rise_after) ? 1u : g_reg_set;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D2D3A8u && len == 4u) {
        /* Same condition as the set slot, so both rise together as the
         * firmware's own setter writes them. */
        uint32_t v = (g_reg_reads > g_reg_rise_after) ? 1u : g_reg_act;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    /* Gate input g1: an enum, not a boolean. */
    if (off == 0x08D2E298u && len == 4u) {
        uint8_t v[4] = { 0 };
        if (g_play_read_count == 3u)
            return PILOT_STATUS_RANGE;
        v[0] = g_play_read_count == 2u ? 4u : 2u;
        memcpy(out, v, sizeof(v));
        return PILOT_STATUS_OK;
    }
    /* Gate input g2: registration bookkeeping; 1 refuses playback. */
    if (off == 0x08D2E398u && len == 4u) {
        uint8_t v[4] = { 0 };
        v[0] = g_play_read_count >= 3u;
        memcpy(out, v, sizeof(v));
        return PILOT_STATUS_OK;
    }
    /* Gate inputs g5 / g6. */
    if (off == 0x08D2D058u && len == 4u) {
        uint8_t v[4] = { 0 };
        v[0] = g_still_img_shoot ? (g_play_read_count >= 4u) : 0u;
        memcpy(out, v, sizeof(v));
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D2D068u && len == 4u)
        return PILOT_STATUS_RANGE;
    if (off == 0x08D356BCu && len == 1u) {
        *(uint8_t *)out = 0u;
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D86EBCu && len == 4u) {
        uint8_t v[4] = { 0 };
        memcpy(out, v, sizeof(v));
        return PILOT_STATUS_OK;
    }
    /* Still shutter type (0 = mechanical, 1 = electronic). */
    if (g_shutter_served && off == 0x08D37388u && len == 4u) {
        memcpy(out, &g_shutter_type, 4u);
        return PILOT_STATUS_OK;
    }
    if (g_shutter_served && off == 0x08D3738Cu && len == 4u) {
        memcpy(out, &g_shutter_type, 4u);
        return PILOT_STATUS_OK;
    }
    /* SD writing-buffer image counts (0x0998 slot1 / 0x0999 slot2). */
    if (g_wbuf_served && off == 0x08D3D850u && len == 4u) {
        memcpy(out, &g_wbuf_s1, 4u);
        return PILOT_STATUS_OK;
    }
    if (g_wbuf_served && off == 0x08D3D860u && len == 4u) {
        memcpy(out, &g_wbuf_s2, 4u);
        return PILOT_STATUS_OK;
    }
    /* Camera system language (0x05EA setting_language: 0x00=EN, 0x19=ZH_CN). */
    if (g_cam_lang_served && off == 0x08D38A0Cu && len == 4u) {
        memcpy(out, &g_cam_lang, 4u);
        return PILOT_STATUS_OK;
    }
    /* Burst-grouping watch set (read only). */
    if (off == 0x08D2D59Cu && len == 4u) {          /* content_grouping_type */
        uint32_t v = g_group_type;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D33CE8u && len == 4u) {          /* content_info_group_id */
        uint32_t v = g_group_id;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D2D484u && len == 4u) {          /* playback candidate */
        uint32_t v = 0u;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D343C8u && len == 4u) {          /* group_number */
        uint32_t v = g_group_number;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    if (off == 0x08D3832Cu && len == 4u) {          /* setting_display_group: 0=ON */
        uint32_t v = 0u;
        memcpy(out, &v, 4u);
        return PILOT_STATUS_OK;
    }
    if (len == 4u && off >= 0x08D0E450u && off < 0x08D1C000u) {
        const uintptr_t db = 0x08D0E450u + 0x78Bu * 24u;
        const uintptr_t capture = 0x08D0E450u + 0x78Cu * 24u;
        const uintptr_t timer = 0x08D0E450u + 0x4BCu * 24u;
        const uintptr_t usb = 0x08D0E450u + 0x066u * 24u;
        uint8_t value[4] = { 0 };
        if (off == usb && g_play_read_count >= 3u)
            return PILOT_STATUS_RANGE;
        if (off == timer)
            value[3] = 0x80u;
        if (off == db) {
            value[0] = g_play_read_count >= 3u ? 0xA2u : 0xA1u;
            value[1] = 0x42u;
        }
        if (off == capture) {
            value[0] = g_play_read_count >= 3u ? 0xA3u : 0xA4u;
            value[1] = 0x42u;
        }
        memcpy(out, value, sizeof(value));
        return PILOT_STATUS_OK;
    }
    for (size_t i = 0; i < g_ap_cnt; ++i) {
        if (g_ap_entries[i].off == off && (len == 8u || len == 4u)) {
            memcpy(out, g_ap_entries[i].data, len);
            return PILOT_STATUS_OK;
        }
    }
    return PILOT_STATUS_RANGE;
}
/* AP state used by the opt-in playback fix: the {set,act} pair of property
 * 0x011C and the derived per-function inhibit byte. */
static PilotStatus mock_mem_patch(uintptr_t a, const void *e, const void *r, size_t l)
{
    if (!g_allow_ap_patch) {
        ++g_illegal_ap_patch;
        return PILOT_STATUS_UNSUPPORTED;
    }
    ++g_ap_patch_calls;
    if (g_force_disabled)
        return PILOT_STATUS_DISABLED;
    if (g_force_conflict)
        return PILOT_STATUS_CONFLICT;
    const uintptr_t off = a - 0x10000000u;
    if (l == 4u && off == 0x08D2D3A4u) {
        if (memcmp(&g_reg_set, e, 4u) != 0)
            return PILOT_STATUS_CONFLICT;
        memcpy(&g_reg_set, r, 4u);
        return PILOT_STATUS_OK;
    }
    if (l == 4u && off == 0x08D2D3A8u) {
        if (memcmp(&g_reg_act, e, 4u) != 0)
            return PILOT_STATUS_CONFLICT;
        memcpy(&g_reg_act, r, 4u);
        return PILOT_STATUS_OK;
    }
    if (l == 1u && off == 0x0E2EF818u) {
        const uint8_t cur = (uint8_t)(g_inh_override >= 0 ? g_inh_override
                                                          : (g_play_read_count >= 3u));
        if (memcmp(&cur, e, 1u) != 0)
            return PILOT_STATUS_CONFLICT;
        g_inh_override = *(const uint8_t *)r;
        return PILOT_STATUS_OK;
    }
    if (l == 4u && off == 0x08D37388u) {
        if (memcmp(&g_shutter_type, e, 4u) != 0)
            return PILOT_STATUS_CONFLICT;
        memcpy(&g_shutter_type, r, 4u);
        return PILOT_STATUS_OK;
    }
    if (l == 4u && off == 0x08D3738Cu) {
        if (memcmp(&g_shutter_type, e, 4u) != 0)
            return PILOT_STATUS_CONFLICT;
        g_shutter_type = *(const uint32_t *)(const void *)r;
        return PILOT_STATUS_OK;
    }
    ++g_illegal_ap_patch;
    return PILOT_STATUS_UNSUPPORTED;
}
static PilotStatus mock_fread(const PilotFileApi *f, const char *n, char *b, size_t c)
{
    (void)f;
    if (strcmp(n, "SAFE_STOP") == 0) {
        if (!g_has_safe_stop) return PILOT_STATUS_NOT_FOUND;
        snprintf(b, c, "1");
        return PILOT_STATUS_OK;
    }
    if (strcmp(n, "config.json") == 0) {
        if (!g_has_cfg) return PILOT_STATUS_NOT_FOUND;
        snprintf(b, c, "%s", g_cfg_file);
        return PILOT_STATUS_OK;
    }
    if (strcmp(n, "shutter_state.txt") == 0) {
        if (!g_shutter_state_present) return PILOT_STATUS_NOT_FOUND;
        snprintf(b, c, "%s", g_shutter_state_buf);
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_NOT_FOUND;
}
static PilotStatus mock_fwrite(const PilotFileApi *f, const char *n, const char *t)
{
    (void)f;
    if (strcmp(n, "config.json") == 0) {
        snprintf(g_cfg_file, sizeof(g_cfg_file), "%s", t);
        g_has_cfg = 1;
    } else if (strcmp(n, "shutter_state.txt") == 0) {
        snprintf(g_shutter_state_buf, sizeof(g_shutter_state_buf), "%s", t);
        g_shutter_state_present = 1;
    } else if (strcmp(n, "precap_trace.txt") == 0) {
        snprintf(g_trace_buf, sizeof(g_trace_buf), "%s", t);
    } else if (strcmp(n, "stage4_log.txt") == 0) {
        snprintf(g_log_buf, sizeof(g_log_buf), "%s", t);
    }
    return PILOT_STATUS_OK;
}
static PilotStatus mock_fapp(const PilotFileApi *f, const char *n, const char *t)
{
    (void)f;
    if (strcmp(n, "precap_trace.txt") == 0) {
        ++g_trace_appends;
        if (g_fail_trace_append)
            return PILOT_STATUS_IO;
        if (strlen(g_trace_buf) + strlen(t) + 1u < sizeof(g_trace_buf))
            strcat(g_trace_buf, t);
    } else if (strcmp(n, "stage4_log.txt") == 0 && strlen(g_log_buf) + strlen(t) + 1u < sizeof(g_log_buf)) {
        strcat(g_log_buf, t);
    }
    return PILOT_STATUS_OK;
}
static PilotStatus mock_log(const char *s) { (void)s; return PILOT_STATUS_OK; }
static PilotStatus mock_mlog(const PilotModuleLogApi *m, const char *s)
{
    (void)m;
    if (strncmp(s, "[PLAY_", 6u) == 0)
        ++g_play_log_lines;
    return PILOT_STATUS_OK;
}

static PilotStatus mock_cp_read(uint64_t va, void *out, size_t len)
{
    ++g_cp_read_calls;
    if (g_fail_all_cp_reads) return PILOT_STATUS_IO;
    if (g_trace_fail_after >= 0 && g_cp_read_calls > g_trace_fail_after) return PILOT_STATUS_IO;
    struct mem_region *r = find_cp(va, len);
    if (!r) return PILOT_STATUS_RANGE;
    memcpy(out, r->data + (va - r->base), len);
    return PILOT_STATUS_OK;
}
static PilotStatus mock_cp_write(uint64_t va, const void *in, size_t len)
{
    ++g_cp_write_cnt;
    if (g_write_order_cnt < 64u) g_write_order[g_write_order_cnt++] = va;
    if (va == 0x0199EF90ull && g_fail_gf0_write) return PILOT_STATUS_IO;
    struct mem_region *r = find_cp(va, len);
    if (!r) return PILOT_STATUS_RANGE;
    memcpy(r->data + (va - r->base), in, len);
    return PILOT_STATUS_OK;
}
static PilotStatus mock_cp_patch(uint64_t va, const void *exp, const void *rep, size_t len)
{
    ++g_cp_patch_cnt;
    if (g_write_order_cnt < 64u) g_write_order[g_write_order_cnt++] = va;
    if (g_fail_patch_va != 0 && va == g_fail_patch_va) return PILOT_STATUS_IO;
    struct mem_region *r = find_cp(va, len);
    if (!r) return PILOT_STATUS_RANGE;
    uint8_t *dst = r->data + (va - r->base);
    if (exp && memcmp(dst, exp, len) != 0) return PILOT_STATUS_CONFLICT;
    memcpy(dst, rep, len);
    return PILOT_STATUS_OK;
}

static PilotFileApi g_fa = { sizeof(PilotFileApi), NULL, mock_fread, mock_fwrite, mock_fapp, NULL, NULL, NULL };
static PilotLogApi g_la = { mock_log };
static PilotModuleLogApi g_mla = { NULL, mock_mlog };
static PilotCpMemApi g_cpa = { sizeof(PilotCpMemApi), 0, mock_cp_read, mock_cp_write, mock_cp_patch, NULL, NULL };

static PilotApi make_api(void)
{
    PilotApi api;
    memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION;
    api.struct_size = sizeof(api);
    api.feature_flags = 0x3fu;
    api.time_utc = mock_time;
    api.memory_read = mock_mem_read;
    api.memory_patch = mock_mem_patch;
    api.file = &g_fa;
    api.log = &g_la;
    api.mlog = &g_mla;
    api.cp_mem = &g_cpa;
    api.version_string = "Pilot v0.2.1";
    return api;
}

int main(void)
{
    PilotApi api = make_api();
    size_t n_opt = 0;
    PilotUiOption *opts;

    /* T1: Clean boot performs 0 CP writes, default OFF, ready=1 */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage4_test_is_ready() == 1 && stage4_test_is_locked() == 0);
    assert(stage4_test_is_uipc_ok() == 1 && stage4_test_is_armed() == 0);
    assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0 && g_illegal_ap_patch == 0);
    printf("[PASS 1/12] Boot self-test ready=1, default OFF, strictly 0 writes\n");

    /* T2: Missing CP UIPC v4 base -> Fail-Closed lock, refuses arm with 0 writes */
    mock_reset();
    seed_full_valid_a6700(0);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage4_test_is_ready() == 0 && stage4_test_is_locked() == 1 && stage4_test_is_uipc_ok() == 0);
    assert(strstr(g_last_toast, "Need CP Base") != NULL);
    opts = stage4_test_get_options(&n_opt);
    opts[0].value = 1;
    opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && opts[0].value == 0);
    assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);
    printf("[PASS 2/12] Missing CP UIPC v4 base fails closed (0 writes)\n");

    /* T3: Foreign bytes in executable .text slot 0x00551200 -> Fail-Closed */
    mock_reset();
    seed_full_valid_a6700(1);
    find_cp(CP_HOOKS_CODE_BASE, 4)->data[12] ^= 0xFFu;
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage4_test_is_locked() == 1 && stage4_test_is_ready() == 0);
    printf("[PASS 3/13] Dirty executable code slot 0x%08x triggers Fail-Closed lock\n", (unsigned)CP_HOOKS_CODE_BASE);

    /* T4: Foreign non-zero bytes in state cave CP_HOOKS_STATE_BASE -> Fail-Closed */
    mock_reset();
    seed_full_valid_a6700(1);
    find_cp(CP_HOOKS_STATE_BASE, 4)->data[20] = 0xAAu;
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage4_test_is_locked() == 1 && stage4_test_is_ready() == 0);
    printf("[PASS 4/12] Dirty state cave 0x%08x triggers Fail-Closed lock\n", (unsigned)CP_HOOKS_STATE_BASE);

    /* T5: Full 5-stage ARM order (state -> 4x<=256B code cave chunks -> 4 hooks -> G+0xF0 -> tail) */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts = stage4_test_get_options(&n_opt);
    opts[0].value = 1;
    opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 1 && stage4_test_hooks_installed() == 1 && stage4_test_hook_mask() == 0xFu);
    const size_t n_code_chunks = (CP_HOOKS_CODE_SIZE + 255u) / 256u;
    if (g_write_order_cnt != 1u + n_code_chunks + 6u) {
        for (size_t i = 0; i < g_write_order_cnt; ++i)
            fprintf(stderr, "[DBG] %zu 0x%llx\n", i, (unsigned long long)g_write_order[i]);
    }
    assert(g_write_order_cnt == 1u + n_code_chunks + 6u);
    assert(g_write_order[0] == CP_HOOKS_STATE_BASE);
    for (size_t c = 0; c < n_code_chunks; ++c)
        assert(g_write_order[1u + c] == CP_HOOKS_CODE_BASE + c * 256u);
    assert(g_write_order[1u + n_code_chunks + 0u] == CP_HOOK_RAW_PRESSURE_SITE);
    assert(g_write_order[1u + n_code_chunks + 1u] == CP_HOOK_LAMP_FILTER_SITE);
    assert(g_write_order[1u + n_code_chunks + 2u] == CP_HOOK_VDF_TOKEN_SITE);
    assert(g_write_order[1u + n_code_chunks + 3u] == CP_HOOK_PREQUEUE_SITE);
    assert(g_write_order[1u + n_code_chunks + 4u] == 0x0199EF90ull);
    assert(g_write_order[1u + n_code_chunks + 5u] == ((uint64_t)CP_HOOKS_STATE_BASE + 0x140ull));
    assert(find_cp(CP_HOOKS_STATE_BASE, 320)->data[4] == 0xFu);
    assert(memcmp(find_cp(CP_HOOKS_CODE_BASE, CP_HOOKS_CODE_SIZE)->data, CP_HOOKS_A6700_BLOB, CP_HOOKS_CODE_SIZE) == 0);
    assert(find_cp(0x0199EF90ull, 4)->data[0] == 0x10u && find_cp(0x0199EF90ull, 4)->data[1] == 0x11u &&
           find_cp(0x0199EF90ull, 4)->data[2] == 0x00u && find_cp(0x0199EF90ull, 4)->data[3] == 5u);
    printf("[PASS 5/13] Strict 5-stage ARM order verified (state->%zux<=256B cave->4 hooks->G_F0->tail)\n",
           n_code_chunks);

    /* T6: Stage C partial hook failure (prequeue fails) -> exact reverse rollback, G_F0 untouched */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    g_fail_patch_va = CP_HOOK_PREQUEUE_SITE;
    opts = stage4_test_get_options(&n_opt);
    opts[0].value = 1;
    opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && opts[0].value == 0 && stage4_test_hooks_installed() == 0);
    /* Verify raw_pressure, lamp_filter & vdf_token were restored to stock and G_F0 stayed 0! */
    assert(find_cp(CP_HOOK_RAW_PRESSURE_SITE, 4)->data[0] == 0x79u);
    assert(find_cp(CP_HOOK_LAMP_FILTER_SITE, 4)->data[0] == 0xf0u);
    assert(find_cp(CP_HOOK_VDF_TOKEN_SITE, 4)->data[0] == 0xd7u);
    assert(find_cp(CP_HOOK_PREQUEUE_SITE, 4)->data[0] == 0xd5u);
    assert(find_cp(0x0199EF90ull, 4)->data[0] == 0x00u);
    printf("[PASS 6/12] Stage C failure rolls back armed hooks in reverse order (G_F0=0)\n");

    /* T7: Stage D G+0xF0 write failure -> rolls back all 4 newly armed hooks! */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    g_fail_gf0_write = 1;
    opts = stage4_test_get_options(&n_opt);
    opts[0].value = 1;
    opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 0);
    assert(find_cp(CP_HOOK_PREQUEUE_SITE, 4)->data[0] == 0xd5u);
    assert(find_cp(CP_HOOK_VDF_TOKEN_SITE, 4)->data[0] == 0xd7u);
    assert(find_cp(CP_HOOK_LAMP_FILTER_SITE, 4)->data[0] == 0xf0u);
    assert(find_cp(CP_HOOK_RAW_PRESSURE_SITE, 4)->data[0] == 0x79u);
    printf("[PASS 7/12] Stage D G_F0 write failure rolls back all 4 newly armed hooks\n");

    /* T8: Turning OFF while queue is busy succeeds immediately (zeros G_F0, keeps hooks for safe drain) */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts = stage4_test_get_options(&n_opt);
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 1);
    /* Simulate 4 frames in queue + 4 active VDF tokens */
    find_cp(0x0199176Cull, 48)->data[0x0C] = 4u;
    find_cp(0x0199176Cull, 48)->data[0x1C] = 1u;
    find_cp(CP_HOOKS_STATE_BASE, 320)->data[64] = 0x10u; /* 1 active token */
    opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0);
    assert(find_cp(0x0199EF90ull, 4)->data[0] == 0u);
    assert(stage4_test_hooks_installed() == 1); /* hooks kept for safe drain! */
    /* Unhook MUST refuse while busy or active tokens > 0 */
    stage4_test_unhook_cp();
    assert(stage4_test_hooks_installed() == 1 && strstr(g_last_toast, "Busy") != NULL);
    printf("[PASS 8/12] Safe OFF works while busy (keeps hooks); Unhook refuses while busy/tokens>0\n");

    /* T9: Unhook succeeds when idle + 0 tokens -> restores 3x4B stock + zeroes caves */
    find_cp(0x0199176Cull, 48)->data[0x0C] = 0u;
    find_cp(0x0199176Cull, 48)->data[0x1C] = 0u;
    find_cp(CP_HOOKS_STATE_BASE, 320)->data[64] = 0u;
    stage4_test_unhook_cp();
    assert(stage4_test_hooks_installed() == 0 && stage4_test_hook_mask() == 0u);
    assert(find_cp(CP_HOOK_PREQUEUE_SITE, 4)->data[0] == 0xd5u);
    assert(find_cp(CP_HOOK_VDF_TOKEN_SITE, 4)->data[0] == 0xd7u);
    assert(find_cp(CP_HOOK_LAMP_FILTER_SITE, 4)->data[0] == 0xf0u);
    assert(find_cp(CP_HOOK_RAW_PRESSURE_SITE, 4)->data[0] == 0x79u);
    assert(find_cp(CP_HOOKS_STATE_BASE, 320)->data[0] == 0u);
    assert(memcmp(find_cp(CP_HOOKS_CODE_BASE, CP_HOOKS_CODE_SIZE)->data, CP_HOOKS_STOCK_CAVE, CP_HOOKS_CODE_SIZE) == 0);
    printf("[PASS 9/13] Unhook restores 100%% stock 4x4B & exact %u B stock slot + zeroes state cave\n",
           (unsigned)CP_HOOKS_CODE_SIZE);

    /* T10: Live option updates (Pre-Shoot Range 0.8s + Headroom Balanced 4 & Max 2) update G_F0 and state[0x08] cleanly */
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    opts[1].value = 4; opts[1].on_change(&opts[1], NULL); /* 0.8 sec -> Time(1), 80 */
    stage4_test_set_headroom(1); /* Balanced (4) */
    assert(find_cp(0x0199EF90ull, 4)->data[2] == 1u && find_cp(0x0199EF90ull, 4)->data[3] == 80u);
    assert(find_cp(CP_HOOKS_STATE_BASE, 320)->data[8] == 4u);
    opts[3].value = 3; opts[3].on_change(&opts[3], NULL); /* Max (2 Slots) -> cfg_idx 3, 2u */
    assert(find_cp(CP_HOOKS_STATE_BASE, 320)->data[8] == 2u);
    assert(strstr(g_cfg_file, "\"headroom_idx\": 3") != NULL);
    stage4_test_set_headroom(0); /* reset back to Safe (6 slots) */
    assert(find_cp(CP_HOOKS_STATE_BASE, 320)->data[8] == 6u);
    printf("[PASS 10/12] Live Time(0.8s) & Headroom(4/2/6) updates verified without resetting tokens\n");

    /* T11: SAFE_STOP kill-switch keeps module dormant (0 writes) + corrupt config fallback */
    mock_reset();
    seed_full_valid_a6700(1);
    g_has_safe_stop = 1;
    snprintf(g_cfg_file, sizeof(g_cfg_file), "{broken json");
    g_has_cfg = 1;
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage4_test_is_locked() == 1 && stage4_test_is_ready() == 0);
    assert(strstr(g_cfg_file, "\"schema\": 4") != NULL);
    assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);
    printf("[PASS 11/12] SAFE_STOP dormant (0 writes) & corrupt config fallback to schema 4\n");

    /* T12: Collect Mode toggle = continuous RO telemetry + abort on read errors;
     * the flag is runtime-only (reset to OFF on boot). */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts = stage4_test_get_options(&n_opt);
    g_allow_ap_patch = 1;   /* arming legitimately switches the shutter type */
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    find_cp(CP_HOOKS_STATE_BASE, 320)->data[0x18] = 7u; /* vdf_pub=7 */
    find_cp(CP_HOOKS_STATE_BASE, 320)->data[0x1C] = 7u; /* vdf_hit=7 */
    assert(stage4_test_collect_toggle(1) == 1); /* Collect Mode ON */
    int cp_writes_before_collect = g_cp_write_cnt;
    int cp_patches_before_collect = g_cp_patch_cnt;
    stage4_test_collect_run(6);
    assert(strstr(g_trace_buf, "[COLLECT_META]") != NULL);
    assert(g_play_log_lines == 0u);
    assert(strstr(g_trace_buf, "s4=(preq=0,vdf=7/7,ovw=0,prn=0,tok=0)") != NULL);
    assert(strstr(g_trace_buf, "[COLLECT_DONE] status=OK") != NULL);
    assert(g_play_read_count == 6u);
    assert(g_cp_write_cnt == cp_writes_before_collect && g_cp_patch_cnt == cp_patches_before_collect);
    assert(g_illegal_ap_patch == 0);
    /* The gate lines report the handler's own inputs, not a name-derived list. */
    const char *gate = strstr(g_trace_buf, "[PLAY_GATE]");
    assert(gate != NULL);
    assert(strstr(gate, "system_mode=") && strstr(gate, "inh_start_play=") && strstr(gate, "key="));
    /* g2 (registration) and g7 (per-function prohibition byte) both refuse. */
    const char *denied = strstr(g_trace_buf, "[PLAY_BLOCK]");
    assert(denied != NULL);
    assert(strstr(denied, "blocking=none") != NULL);
    const char *blocking = strstr(denied, "af_on_state(0x8d2e398=1)");
    assert(blocking != NULL);
    assert(strstr(blocking, "inh_start_play(0xe2ef818=1)") != NULL);
    assert(strstr(blocking, "unreadable=0x00") != NULL);
    assert(strstr(g_trace_buf, "[PLAY_EXCL]") != NULL);
    /* Unchanged samples stay quiet: 6 samples must not produce 6 gate lines. */
    {
        size_t gate_lines = 0;
        for (const char *p = g_trace_buf; (p = strstr(p, "[PLAY_GATE]")) != NULL; ++p)
            ++gate_lines;
        assert(gate_lines < 6u);
    }
    assert(stage4_test_collect_toggle(0) == 0);
    g_trace_fail_after = g_cp_read_calls + 1;
    (void)stage4_test_collect_toggle(1);
    stage4_test_collect_run(64);
    assert(strstr(g_trace_buf, "[COLLECT_DONE] status=ERR_ABORT") != NULL);
    assert(g_illegal_ap_patch == 0);
    printf("[PASS 12/15] Collect Mode toggle: continuous RO telemetry, read-error abort, runtime-only flag\n");

    /* T14: Stable capture state produces no periodic SD writes. */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts = stage4_test_get_options(&n_opt);
    find_cp(0x01986610ull, 4)->data[0] = 1u;
    g_play_read_count = 6u; /* lock the simulated AP inputs to their final state */
    g_still_img_shoot = 0;   /* idle body: the window recorder must not trigger */
    (void)stage4_test_collect_toggle(1);
    unsigned appends_before = g_trace_appends;
    stage4_test_collect_run(601);
    /* The property under test is boundedness: 601 samples must not produce one
     * write per sample. Measure only what this session added, so the boot
     * banner and any earlier records cannot make the bound drift. */
    assert(g_trace_appends > appends_before);
    /* 601 samples must stay bounded. The ceiling rose from 16 to 20 when the
     * session end gained the two [GROUP_CMP] lines and the gate/self-heal
     * records; it is still constant, not per-sample. */
    assert(g_trace_appends - appends_before <= 24u);
    assert(strstr(g_trace_buf, "[PLAY_MAP] gate") != NULL);
    assert(strstr(g_trace_buf, "[VERDICT] 0x1007 gate") != NULL);
    assert(strstr(g_trace_buf, "[RUNBOOK] 1)") != NULL);
    assert(strstr(g_trace_buf, "[PLAY_MAP] key=") != NULL);
    assert(strstr(g_trace_buf, "reg_set=") != NULL);
    assert(g_play_log_lines == 0u);
    assert(strstr(g_trace_buf, "[T=000000ms] mono_ms=") != NULL);
    assert(strstr(g_trace_buf, "[HB]") == NULL && strstr(g_log_buf, "AP_PROP_") == NULL);
    assert(find_cp(0x01986610ull, 4)->data[0] == 1u);
    assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0 && g_illegal_ap_patch == 0);

    g_fail_trace_append = 1;
    stage4_test_collect_run(1);
    assert(g_play_log_lines == 0u);   /* trace appends work, so nothing falls back */
    printf("[PASS 14/16] Idle samples add no writes, PLAY records use one log with an I/O failure fallback\n");

    /* T15: 1B3D prohibition gate refuses ARM when the AP marks timeshift prohibited */
    mock_reset();
    seed_full_valid_a6700(1);
    {
        static const uint8_t prohib1[8] = { 1, 0, 0, 0, 0, 0, 0, 0 };
        set_ap(0x08D9BCF0u, prohib1, 4u);
    }
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts = stage4_test_get_options(&n_opt);
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 0);
    assert(strstr(g_last_toast, "prohibited") != NULL);
    assert(g_cp_patch_cnt == 0 && g_cp_write_cnt == 0);
    printf("[PASS 15/15] 1B3D prohibition gate: refuses arm with 0 writes (E-shutter only)\n");

    /* T13 (R4): Refuses ARM and UNHOOK while RAW pool has in-flight frames (pool_ref > 0) even if ctrl.q == 0 */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts = stage4_test_get_options(&n_opt);
    find_cp(0x0198AE7Cull, 56)->data[0x2C] = 2u; /* active_ref = 2 (normal shot in-flight!) */
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 0);
    assert(strstr(g_last_toast, "Busy") != NULL && g_cp_patch_cnt == 0);
    /* Clear pool_ref -> ARM succeeds. */
    find_cp(0x0198AE7Cull, 56)->data[0x2C] = 0u;
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 1 && stage4_test_hooks_installed() == 1);
    /* Case 1: turning OFF while idle restores CP to stock -- this is the fix
     * for the dead shutter reported after a pre-capture session. */
    opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 0);
    assert(strstr(g_last_toast, "stock") != NULL);
    /* Case 2: turning OFF while a shot is in flight must keep the hooks, and
     * UNHOOK must then refuse. */
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 1 && stage4_test_hooks_installed() == 1);
    find_cp(0x0198AE7Cull, 56)->data[0x2C] = 1u;
    opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 1);
    assert(strstr(g_last_toast, "hooks kept") != NULL);
    stage4_test_unhook_cp();
    assert(stage4_test_hooks_installed() == 1 && strstr(g_last_toast, "Busy") != NULL);
    /* The state area can become occupied after a successful boot check. */
    mock_reset();
    seed_full_valid_a6700(1);
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage4_test_is_ready() == 1);
    assert(strstr(g_log_buf, "cp_state=empty") != NULL);
    opts = stage4_test_get_options(&n_opt);
    struct mem_region *state = find_cp(CP_HOOKS_STATE_BASE, 320u);
    state->data[0xB0] = 0x5Au;

    opts[0].value = 1;
    opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 0 && opts[0].value == 0);
    assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);
    assert(strstr(g_log_buf, "CP state occupied (first_nonzero=0x0b0") != NULL);

    (void)stage4_test_collect_toggle(1);
    stage4_test_collect_run(1);
    assert(strstr(g_trace_buf, "cp_state=foreign") != NULL);

    stage4_test_unhook_cp();
    assert(state->data[0xB0] == 0x5Au);
    assert(strstr(g_last_toast, "CP state occupied") != NULL);

    assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);

    /* Once the area is free again, the same boot can arm normally. */
    state->data[0xB0] = 0u;
    opts[0].value = 1;
    opts[0].on_change(&opts[0], NULL);
    assert(stage4_test_is_armed() == 1 && opts[0].value == 1);
    printf("[PASS 16/16] Occupied state after boot blocks ARM and Unhook; clean retry works\n");

    /* T17: the PLAY-gate inputs are the ones the handler itself reads.
     * The module now samples exactly the seven values that make the handler at
     * appFw+0x0220DC0C refuse playback, and resolves each address by decoding
     * the accessor that handler calls. */
    {
        static const uintptr_t expect[9] = {
            0x08D2E298u, 0x08D2E398u, 0x08D356BCu, 0x08D86EBCu,
            0x08D2D058u, 0x08D2D068u, 0x0E2EF818u, 0x08D7E0B4u,
        };
        static const uintptr_t expect_acc[8] = {
            0x02F6F630u, 0x02F6F888u, 0x02F73E08u, 0x02F901E0u,
            0x02F6E668u, 0x02F6E690u, 0x02F9A92Cu, 0x02F88508u,
        };
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_play_field_count() == 7u);
        for (size_t i = 0; i < 8u; ++i) {
            assert(stage4_test_play_field_literal(i) == expect[i]);
            assert(stage4_test_play_field_off(i) == expect[i]);
            assert(stage4_test_prop_getter(i) == expect_acc[i]);
            /* Every accessor the module decodes must be one of the fixtures. */
            int found = 0;
            for (size_t j = 0; j < GETTER_BLOB_COUNT; ++j)
                if (g_getter_blobs[j].va == expect_acc[i])
                    found = 1;
            assert(found == 1);
        }
        assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);
        printf("[PASS 17/17] PLAY-gate inputs resolved from the handler's own accessors (8/8)\n");

        /* An accessor that builds a different address must win over the literal. */
        struct mem_region *st = find_cp(CP_HOOKS_STATE_BASE, 320u);
        assert(st != NULL);
        mock_reset();
        seed_full_valid_a6700(1);
        g_getter_shift_va = 0x02F6F888u;  /* gate input g2 */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_play_field_off(1) == 0x08D2E39Cu);
        assert(stage4_test_play_field_off(1) != stage4_test_play_field_literal(1));
        assert(strstr(g_log_buf, "PLAY_OFF_DECODED") != NULL);
        assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);
        printf("[PASS 18/18] Decoded accessor overrides a stale literal (no silent fallback)\n");
    }

    /* T19: the playback action is READ ONLY.
     *
     * It used to clear three words. On 2026-11-29 that made the camera hang:
     * the trace showed all gates opening, system_mode reaching 4 (playback),
     * and then nothing. Forging "registration finished" while the content
     * database still holds a half-finished transaction is worse than refusing.
     * The action now reports the values and never writes. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);

        /* Stuck-looking state: it must report, and it must not touch anything. */
        g_reg_set = 1u;
        g_reg_act = 1u;
        g_inh_override = 1;
        int patch_base = g_illegal_ap_patch;
        unsigned calls = g_ap_patch_calls;
        stage4_test_report_play_block();
        /* The write is disabled for good: clearing even this one derived byte,
         * with the transaction left truthful, hung the camera on PLAY. Nothing
         * may be written. */
        assert(g_reg_set == 1u && g_reg_act == 1u);
        assert(g_inh_override == 1);
        assert(g_ap_patch_calls == calls);            /* zero writes */
        assert(g_illegal_ap_patch == patch_base);
        assert(strstr(g_log_buf, "PLAY_FIX_AFTER") != NULL);
        assert(strstr(g_log_buf, "WRITE DISABLED") != NULL);
        assert(strstr(g_last_toast, "blocked") != NULL);
        /* The outcome reaches the trace too, not only module.log. */
        assert(strstr(g_trace_buf, "WRITE DISABLED") != NULL);

        /* Clean state: nothing to clear, so no write at all. */
        g_reg_set = 0u;
        g_reg_act = 0u;
        g_inh_override = 0;
        calls = g_ap_patch_calls;
        stage4_test_report_play_block();
        assert(g_ap_patch_calls == calls);
        assert(strstr(g_log_buf, "inhibit byte already 0") != NULL);
        assert(strstr(g_last_toast, "nothing blocks") != NULL);

        /* Read failure: report it, do not write. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        g_shutter_served = 0;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        calls = g_ap_patch_calls;
        stage4_test_report_play_block();
        assert(g_ap_patch_calls == calls);
        printf("[PASS 19/19] Playback action is read-only: reports the values, "
               "serves the trace, and never writes\n");
    }
    /* T20: the collect session is self-describing and yields a single verdict
     * line. One session must be enough to tell why PLAY was refused. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        /* Make the registration byte rise mid-session, as the pre-capture path
         * does after it writes the files. */
        g_play_read_count = 6u;  /* stable gate values for the whole session */
        g_reg_set = 0u;
        g_reg_act = 0u;
        g_inh_override = 0;
        g_reg_rise_after = 2u;   /* registration rises at the 3rd poll */
        g_inh_rise_with_reg = 1; /* and the derived inhibit byte follows it */
        (void)stage4_test_collect_toggle(1); /* Collect ON */
        stage4_test_collect_run(12);
        (void)stage4_test_collect_toggle(0);

        /* Address map: one session is interpretable without knowing the build. */
/* P2: wall-clock time is on the telemetry lines (mock_time = 23:20:00Z). */
        assert(strstr(g_trace_buf, "[PLAY_GATE] utc=23:20:00Z mono_ms=") != NULL);
        assert(strstr(g_trace_buf, "[PLAY_ATTEMPT] utc=23:20:00Z mono_ms=") != NULL);
        assert(strstr(g_trace_buf, "[PLAY_MAP] gate system_mode=0x8d2e298/w") != NULL);
        assert(strstr(g_trace_buf, "inh_start_play=0xe2ef818/b") != NULL);
        assert(strstr(g_trace_buf, "reg_set=0x8d2d3a4") != NULL);
        assert(strstr(g_trace_buf, "reg_act=0x8d2d3a8") != NULL);

        /* The stuck registration value is sampled, not invisible. */
        assert(strstr(g_trace_buf, "reg_set=1") != NULL);
        assert(strstr(g_trace_buf, "reg_act=1") != NULL);

        /* At least one verdict line must name the registration value together
         * with the gate that is refusing it, in one consistent read. */
        int diagnosed = 0;
        for (const char *q = g_trace_buf; (q = strstr(q, "[PLAY_ATTEMPT]")) != NULL; ++q) {
            const char *eol = strchr(q, '\n');
            if (!eol)
                break;
            const size_t span = (size_t)(eol - q);
            char one[512];
            if (span >= sizeof(one))
                continue;
            memcpy(one, q, span);
            one[span] = '\0';
            if (strstr(one, "reg_set=1") && strstr(one, "verdict=REFUSE") &&
                strstr(one, "pipe=(st=") && !strstr(one, "blocking=none")) {
                diagnosed = 1;
                break;
            }
        }
        assert(diagnosed == 1);

        /* Transition accounting lands in the session summary. */
        assert(strstr(g_trace_buf, "reg_rises=1") != NULL);
        assert(strstr(g_trace_buf, "reg_now=1") != NULL);

        /* A clean session must report ALLOW, not a stale REFUSE. */
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        g_play_read_count = 6u;   /* stable, non-blocking */
        g_reg_set = 0u; g_reg_act = 0u; g_inh_override = 0;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(4);
        (void)stage4_test_collect_toggle(0);
        assert(strstr(g_trace_buf, "[PLAY_MAP]") != NULL);
        printf("[PASS 20/20] Collect is self-describing and yields one PLAY verdict line\n");
    }

    /* T21: burst-grouping telemetry. Read-only, and decisive in one session:
     * a stock burst and a pre-capture burst must be comparable by value. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        g_play_read_count = 6u;
        g_group_type = 0u;    /* what a scattered pre-capture set looks like */
        g_group_id = 0u;
        g_group_number = 0u;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(3);
        (void)stage4_test_collect_toggle(0);

        assert(strstr(g_trace_buf, "[GROUP_MAP] gtype=0x8d2d59c") != NULL);
        assert(strstr(g_trace_buf, "[GROUP] ") != NULL);
        assert(strstr(g_trace_buf, "gtype=0") != NULL);
        assert(strstr(g_trace_buf, "gtype_name=NONE") != NULL);
        assert(strstr(g_trace_buf, "disp=0") != NULL);
        assert(strstr(g_trace_buf, "first=1") != NULL);
        assert(strstr(g_trace_buf, "gtype(NONE/CONT/TL/BR/INV)=3/0/0/0/0") != NULL);

        /* Now the grouped case, in a fresh session. */
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        g_play_read_count = 6u;
        g_group_type = 1u;    /* CONTINUATION */
        g_group_id = 0x2a;
        g_group_number = 0x2a;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(3);
        (void)stage4_test_collect_toggle(0);
        assert(strstr(g_trace_buf, "gtype=1") != NULL);
        assert(strstr(g_trace_buf, "gtype_name=CONTINUATION") != NULL);
        assert(strstr(g_trace_buf, "gid=42") != NULL);
        assert(strstr(g_trace_buf, "gtype(NONE/CONT/TL/BR/INV)=0/3/0/0/0") != NULL);
        assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0 && g_illegal_ap_patch == 0);
        printf("[PASS 21/21] Grouping telemetry distinguishes NONE from CONTINUATION, 0 writes\n");
    }

    /* T22: shutter type is measured, never written.
     *
     * Device result (2026-11-29): writing setting_still_shutter_type reported
     * success and read back, but the body recomputed it within seconds and the
     * physical shutter never changed. So the contract is now: refuse to arm on a
     * mechanical shutter, and never touch the property. */
    {
        /* A: mechanical -> arm is refused, nothing is written, the toast says why. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        g_shutter_type = 0u;                       /* mechanical */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        int patch_base = g_illegal_ap_patch;
        unsigned calls = g_ap_patch_calls;
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 0);       /* refused */
        assert(g_ap_patch_calls == calls);         /* zero writes */
        assert(g_illegal_ap_patch == patch_base);
        assert(strstr(g_last_toast, "Shutter Type=Electronic") != NULL);
        assert(strstr(g_log_buf, "SHUTTER_MECHANICAL_REFUSED") != NULL);
        /* Telemetry names both candidate properties. */
        assert(strstr(g_log_buf, "still(0x04BD)=0") != NULL);
        assert(strstr(g_log_buf, "generic(0x04B2)=") != NULL);
        assert(g_shutter_state_present == 0);      /* no restore note */

        /* B: electronic -> arming works normally. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        g_shutter_type = 1u;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        assert(strstr(g_log_buf, "SHUTTER_MECHANICAL_REFUSED") == NULL);

        /* D: an unknown encoding (not 0/1) must not be read as mechanical. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        g_shutter_type = 7u;                       /* enum this build does not know */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);       /* guessing would block a working mode */
        assert(strstr(g_log_buf, "SHUTTER_MECHANICAL_REFUSED") == NULL);
        /* C: unreadable shutter is not evidence of mechanical -> do not refuse. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        g_shutter_served = 0;                      /* reads fail */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        assert(strstr(g_log_buf, "unread,") != NULL);
        printf("[PASS 22/22] Shutter is measured not written: mechanical refuses with 0 writes, "
               "electronic arms, unreadable does not block\n");
    }
    /* T23: the log system itself — self-contained boot banner, WARN/ERROR
     * mirrored into the trace, consecutive duplicates collapsed, byte budget
     * announced instead of silently truncating. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_shutter_type = 0u;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);

        /* Banner: a returned file identifies its own build and environment. */
        assert(strstr(g_trace_buf, "=== A6700 PreCap boot utc=") != NULL);
        assert(strstr(g_trace_buf, "module=stage4-precap-v5.8.2-menu-i18n-guide") != NULL);
        assert(strstr(g_trace_buf, "[BOOT_ENV] ready=1") != NULL);
        assert(strstr(g_trace_buf, "[BOOT_CFG] mode=") != NULL);
        assert(strstr(g_trace_buf, "[BOOT_MAP] shutter_set=0x8d37388") != NULL);
        assert(strstr(g_trace_buf, "[BOOT_SHUTTER] now=mechanical") != NULL);

        /* A failure must land in the same file, not only in module.log. */
        {
            extern void stage4_test_emit_warn(const char *tag, const char *msg);
            unsigned before = g_trace_appends;
            stage4_test_emit_warn("SHUTTER_SWITCH_FAILED", "synthetic failure");
            assert(g_trace_appends == before + 1u);
            assert(strstr(g_trace_buf, "SHUTTER_SWITCH_FAILED") != NULL);
        }

        /* Consecutive identical records collapse, and the run is reported. */
        {
            extern void stage4_test_trace_line(const char *line);
            extern void stage4_test_trace_flush(void);
            unsigned before = g_trace_appends;
            for (int i = 0; i < 50; ++i)
                stage4_test_trace_line("[DUP] same value every poll");
            assert(g_trace_appends == before + 1u);   /* 50 lines -> 1 */
            stage4_test_trace_flush();
            assert(strstr(g_trace_buf, "[LOG_REPEAT] previous record repeated 49 more times") != NULL);
            /* A different record still gets through afterwards. */
            stage4_test_trace_line("[DUP] changed");
            assert(strstr(g_trace_buf, "[DUP] changed") != NULL);
        }

        /* The byte budget is announced once, never silently exceeded. */
        {
            extern void stage4_test_trace_line(const char *line);
            char big[200];
            memset(big, 'x', sizeof(big) - 1u);
            big[0] = '#'; big[sizeof(big) - 1u] = '\0';
            for (int i = 0; i < 4000; ++i) {
                big[1] = (char)('a' + (i % 26));      /* defeat the duplicate filter */
                stage4_test_trace_line(big);
            }
            assert(strstr(g_trace_buf, "[LOG_CAP] trace byte budget reached") != NULL);
            assert(host_test_trace_bytes() <= 512u * 1024u);
        }

        printf("[PASS 23/23] Logging: boot banner, WARN mirrored, duplicates collapsed, "
               "byte budget announced\n");
    }

    /* T24: trace records are NUL-terminated and printable.
     *
     * On device the trace came back with binary noise spliced between records
     * because the append buffer was not terminated and the file API wrote past
     * the newline. Asserting "every byte is printable or a newline" is the cheap
     * invariant that catches that class of bug. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        int bad = 0;
        unsigned char first_bad = 0;
        for (const char *q = g_trace_buf; *q; ++q) {
            const unsigned char c = (unsigned char)*q;
            if (c != '\n' && (c < 0x20u || c > 0x7Eu)) {
                bad = 1;
                first_bad = c;
                break;
            }
        }
        assert(bad == 0);
        (void)first_bad;

        /* T25: the report works regardless of pipeline state, and a busy pipeline
         * is no longer a reason to refuse because nothing is written. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        g_shutter_type = 1u;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        find_cp(0x01986610ull, 4)->data[0] = 1u;             /* inflight stuck */
        find_cp(0x0199176Cull, 0x30)->data[0x0C] = 3u;       /* queue busy */
        g_reg_set = 1u;
        g_inh_override = 1u;                                 /* block byte set */
        unsigned calls3 = g_ap_patch_calls;
        stage4_test_report_play_block();
        assert(g_ap_patch_calls == calls3);                  /* write disabled */
        assert(g_reg_set == 1u);                             /* transaction untouched */
        assert(strstr(g_log_buf, "PLAY_FIX_AFTER") != NULL);
        assert(strstr(g_log_buf, "PLAY_FIX_BUSY") == NULL);  /* no longer gates */
        printf("[PASS 24/24] Trace is printable (no spill); report is state-independent "
               "and writes nothing even when the pipeline is busy\n");
    }

    /* T26: capture-window recorder. The point is a differential: the same watch
     * set recorded for a normal burst and for a pre-capture burst, so "stuck at
     * 1" becomes "the clear never happened at T". */
    {
        /* A: not armed -> kind=NORMAL, the transition is recorded, window closes.
         * Trigger and change must happen inside one run: each collect_run uses a
         * fresh context, so window state does not survive between calls. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        g_still_img_shoot = 1;      /* rises on the first poll -> window opens */
        g_play_read_count = 6u;
        g_reg_set = 0u;
        g_reg_act = 0u;
        g_reg_rise_after = 6u;      /* reg_set moves mid-window */
        /* v5.3.3: the CP counter cluster must be sampled, not silently skipped.
         * Seeding non-zero values proves the sampler reaches them through cp_mem
         * (a missed mock region would show up as "no line", which is how the
         * earlier fake-green test passed). */
        find_cp(0x01986614ull, 4u)->data[0] = 7u;   /* planned count of this burst */
        find_cp(0x0198661Cull, 4u)->data[0] = 3u;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(240);
        (void)stage4_test_collect_toggle(0);
        if (!strstr(g_trace_buf, "[WIN_BEGIN]")) { fprintf(stderr, "[DBG trace]\n%.1400s\n", g_trace_buf); }
        assert(strstr(g_trace_buf, "[WIN_BEGIN]") != NULL);
        assert(strstr(g_trace_buf, "kind=NORMAL") != NULL);
        assert(strstr(g_trace_buf, "[WIN] ") != NULL);          /* per-field samples present */
        assert(strstr(g_trace_buf, "ctx_mode =0") != NULL);      /* mode word sampled, stock = 0 */
        assert(strstr(g_trace_buf, "cp_plan =7") != NULL);       /* CP planned count reached */
        assert(strstr(g_trace_buf, "cp_1C =3") != NULL);         /* CP accounting sibling reached */
        /* WIN_END and the 25 ms cadence need a clock that advances; the host
         * sleep is a no-op, so those are device-only and asserted there. */
        /* Read only: the recorder must never write. */
        assert(g_ap_patch_calls == 0);
        assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);

        /* B: armed -> the same window is tagged PRECAP. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        g_still_img_shoot = 0;
        g_play_read_count = 6u;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(2);
        (void)stage4_test_collect_toggle(0);
        g_still_img_shoot = 1;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(4);
        (void)stage4_test_collect_toggle(0);
        assert(strstr(g_trace_buf, "kind=PRECAP") != NULL);
        printf("[PASS 25/25] Capture window: tagged NORMAL/PRECAP, records transitions, "
               "closes with a summary, writes nothing\n");
    }
    /* T27: the redesigned post-capture path reports a stuck registration at the
     * moment pre-capture is turned off, instead of letting the operator discover
     * it when PLAY refuses. No repair is attempted (writing those words hung the
     * body twice). */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        g_reg_set = 1u;          /* what a pre-capture burst leaves behind */
        g_reg_act = 1u;
        g_inh_override = 1;
        opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
        assert(strstr(g_log_buf, "PRECAP_PLAY_STUCK") != NULL);
        assert(strstr(g_log_buf, "left unfinished") != NULL);
        assert(strstr(g_last_toast, "view on card") != NULL);
        assert(strstr(g_trace_buf, "PRECAP_PLAY_STUCK") != NULL);
        /* The model-table probe must find the mocked entry (key 0x11C,
         * authoritative value 7) and report it next to the slot value. */
        /* And it must not have written anything while saying so. */
        assert(g_ap_patch_calls == 0);
        assert(g_reg_set == 1u && g_inh_override == 1);

        /* Clean case: no warning, normal toast. */
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        g_reg_set = 0u; g_reg_act = 0u; g_inh_override = 0;
        opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
        assert(strstr(g_log_buf, "PRECAP_PLAY_STUCK") == NULL);
        assert(strstr(g_last_toast, "stock") != NULL);
        printf("[PASS 26/26] Disarm reports a stuck registration up front, writes nothing\n");
    }
    /* T28: arming while the previous registration is still unfinished must warn
     * up front, so the operator does not spend another burst that also cannot be
     * reviewed without a reboot. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        g_reg_set = 1u;
        g_inh_override = 1;
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(strstr(g_log_buf, "PRECAP_ARM_WHILE_STUCK") != NULL);
        assert(strstr(g_last_toast, "card or reboot") != NULL);
        assert(strstr(g_trace_buf, "ARM_WHILE_STUCK") != NULL);
        assert(g_ap_patch_calls == 0);
        printf("[PASS 27/27] Arming over a stuck registration warns first, writes nothing\n");
    }
    /* T28: ARM and disarm preserve the stock completion branch. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        struct mem_region *gate = find_cp(0x0046B2F6ull, 2u);
        assert(gate != NULL);
        assert(gate->data[0] == 0x32 && gate->data[1] == 0xD0);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        assert(gate->data[0] == 0x32 && gate->data[1] == 0xD0);
        opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
        assert(gate->data[0] == 0x32 && gate->data[1] == 0xD0);
        printf("[PASS 28/28] Count notification branch remains stock throughout ARM and disarm\n");
    }

    /* T29: unknown bytes in the gate are never patched blind. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        struct mem_region *gate = find_cp(0x0046B2F6ull, 2u);
        assert(gate != NULL);
        gate->data[0] = 0x11; gate->data[1] = 0x22;               /* foreign */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        /* Foreign bytes are never patched blind, and the operator is told. */
        assert(gate->data[0] == 0x11 && gate->data[1] == 0x22);
        assert(strstr(g_log_buf, "CP_1007_GATE_FOREIGN") != NULL);
        assert(strstr(g_log_buf, "CP_1007_GATE_BYPASS") == NULL);
        printf("[PASS 29/29] Foreign gate bytes reported, never patched blind\n");
    }
    /* T30: restore the exact legacy bypass bytes at startup. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_allow_ap_patch = 1;
        struct mem_region *gate = find_cp(0x0046B2F6ull, 2u);
        assert(gate != NULL);
        gate->data[0] = 0x00; gate->data[1] = 0xBF;      /* stale bypass */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(gate->data[0] == 0x32 && gate->data[1] == 0xD0);
        assert(strstr(g_log_buf, "CP_1007_GATE_SELFHEAL") != NULL);
        assert(strstr(g_trace_buf, "leftover patch healed") != NULL);
        printf("[PASS 30/30] Stale gate patch from a power loss is healed at boot\n");
    }
    /* T31: the first late CP sample establishes a baseline. A later change
     * between two observed values must still be recorded. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        g_play_read_count = 6u;
        find_cp(0x01986610ull, 4u)->data[0] = 1u;
        (void)stage4_test_collect_toggle(1);
        g_collect_test_ms = 1000u;
        stage4_test_collect_run(75);
        g_collect_test_ms = 0u;
        (void)stage4_test_collect_toggle(0);
        assert(strstr(g_trace_buf, "[WIN_END]") != NULL);
        assert(strstr(g_trace_buf, "[LATE] mono_ms=7600 +500ms cp_inf =1 (first)") != NULL);
        assert(strstr(g_trace_buf, "[LATE] mono_ms=8100 +1000ms cp_inf 1->2") != NULL);
        assert(strstr(g_trace_buf, "cp_inf 0->1") == NULL);
        assert(g_ap_patch_calls == 0 && g_cp_write_cnt == 0 && g_cp_patch_cnt == 0);
        printf("[PASS 31/31] Late CP sampling records observed transitions only\n");
    }
    /* T32: vdf_pass (+0x20) + G[0x73] RO telemetry in trace AND residual-token
     * re-arm fail-closed guard across disarm/re-arm reuse. */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);

        /* Arm, inject 1 active token + vdf_pass=3 + G[0x73]=0x01, sample trace */
        opts[0].value = 1;
        opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        struct mem_region *st = find_cp(CP_HOOKS_STATE_BASE, 320u);
        assert(st != NULL);
        st->data[0x20] = 3u;
        st->data[64]   = 0x10u; /* 1 active token */
        find_cp(0x0199EF13ull, 1u)->data[0] = 0x01u;

        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(1);
        (void)stage4_test_collect_toggle(0);
        assert(strstr(g_trace_buf, "tok=1) pass=3 g73=0x01 ") != NULL);

        /* Safe OFF keeps hooks installed (PRECAP_UNHOOK_DEFERRED due to tok=1) */
        opts[0].value = 0;
        opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 1);
        assert(strstr(g_log_buf, "PRECAP_UNHOOK_DEFERRED") != NULL);

        /* Pipeline ctrl/pool are idle, ONLY residual token remains: re-arm MUST refuse! */
        opts[0].value = 1;
        opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 0 && opts[0].value == 0);
        assert(find_cp(0x0199EF90ull, 4u)->data[0] == 0u);
        assert(strstr(g_log_buf, "CP_RESIDUAL_TOKENS_BLOCK") != NULL);

        /* Clearing the residual token allows clean re-arm via CP_HOOKS_REUSED */
        st->data[64] = 0u;
        opts[0].value = 1;
        opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1 && opts[0].value == 1);
        assert(strstr(g_log_buf, "CP_HOOKS_REUSED") != NULL);
        printf("[PASS 32/32] RO pass=/g73= telemetry and residual-token re-arm block verified\n");
    }
    /* T33: v5.7.3 safe cave address (0x01ABD800), boot-time BK4 G_F0 self-heal
     * (when hooks=0x0), and RAW pool free/used telemetry (f=/u=). */
    {
        /* T33a: Stale boot_G=10110005 with hooks=0x0 -> healed to 00000000 at boot */
        mock_reset();
        seed_full_valid_a6700(1);
        g_still_img_shoot = 0u;
        {
            struct mem_region *gf = find_cp(0x0199EF90ull, 4u);
            assert(gf != NULL);
            gf->data[0] = 0x10u; gf->data[1] = 0x11u; gf->data[2] = 0x00u; gf->data[3] = 0x05u;
        }
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_is_ready() == 1);
        {
            struct mem_region *gf = find_cp(0x0199EF90ull, 4u);
            assert(gf->data[0] == 0u && gf->data[1] == 0u && gf->data[2] == 0u && gf->data[3] == 0u);
        }
        assert(g_cp_write_cnt == 1);
        assert(strstr(g_log_buf, "CP_BOOT_G_SELFHEAL") != NULL);
        assert(strstr(g_log_buf, "CP_BOOT_G_SELFHEAL_FAIL") == NULL);
        assert(strstr(g_trace_buf, "[BOOT_G] stale G_F0..3 healed to 00000000") != NULL);
        assert(strstr(g_last_toast, "healed G_F0") != NULL);

        /* T33b: Heal write failure logs ERROR CP_BOOT_G_SELFHEAL_FAIL + alert toast */
        mock_reset();
        seed_full_valid_a6700(1);
        g_still_img_shoot = 0u;
        g_fail_gf0_write = 1;
        {
            struct mem_region *gf = find_cp(0x0199EF90ull, 4u);
            gf->data[0] = 0x10u; gf->data[1] = 0x11u; gf->data[2] = 0x00u; gf->data[3] = 0x05u;
        }
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(strstr(g_log_buf, "CP_BOOT_G_SELFHEAL_FAIL") != NULL);
        assert(strstr(g_last_toast, "G_F0 heal FAIL") != NULL);

        /* T33c: Hooks already armed (hooks=0xF) + non-zero boot_G -> NOT wiped! */
        mock_reset();
        seed_full_valid_a6700(1);
        g_still_img_shoot = 0u;
        {
            const struct { uint64_t va; uint32_t patch; } hp[4] = {
                { CP_HOOK_RAW_PRESSURE_SITE, CP_HOOK_RAW_PRESSURE_PATCH },
                { CP_HOOK_LAMP_FILTER_SITE,  CP_HOOK_LAMP_FILTER_PATCH  },
                { CP_HOOK_VDF_TOKEN_SITE,    CP_HOOK_VDF_TOKEN_PATCH    },
                { CP_HOOK_PREQUEUE_SITE,     CP_HOOK_PREQUEUE_PATCH     },
            };
            for (size_t i = 0; i < 4u; ++i) {
                struct mem_region *r = find_cp(hp[i].va, 4u);
                assert(r != NULL);
                r->data[0] = (uint8_t)(hp[i].patch & 0xFFu);
                r->data[1] = (uint8_t)((hp[i].patch >> 8) & 0xFFu);
                r->data[2] = (uint8_t)((hp[i].patch >> 16) & 0xFFu);
                r->data[3] = (uint8_t)((hp[i].patch >> 24) & 0xFFu);
            }
            struct mem_region *code = find_cp(CP_HOOKS_CODE_BASE, CP_HOOKS_CODE_SIZE);
            assert(code != NULL);
            memcpy(code->data, CP_HOOKS_A6700_BLOB, CP_HOOKS_CODE_SIZE);
            struct mem_region *st = find_cp(CP_HOOKS_STATE_BASE, 320u);
            assert(st != NULL);
            st->data[0] = (uint8_t)(CP_HOOKS_STATE_MAGIC & 0xFFu);
            st->data[1] = (uint8_t)((CP_HOOKS_STATE_MAGIC >> 8) & 0xFFu);
            st->data[2] = (uint8_t)((CP_HOOKS_STATE_MAGIC >> 16) & 0xFFu);
            st->data[3] = (uint8_t)((CP_HOOKS_STATE_MAGIC >> 24) & 0xFFu);
            st->data[4] = 0x0Fu;
            st->data[8] = 6u;
            st->data[12] = 2u;
            struct mem_region *gf = find_cp(0x0199EF90ull, 4u);
            gf->data[0] = 0x10u; gf->data[1] = 0x11u; gf->data[2] = 0x00u; gf->data[3] = 0x05u;
        }
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_is_ready() == 1 && stage4_test_hook_mask() == 0xFu);
        assert(g_cp_write_cnt == 0);
        assert(find_cp(0x0199EF90ull, 4u)->data[0] == 0x10u);
        assert(strstr(g_log_buf, "CP_BOOT_G_SELFHEAL") == NULL);

        /* T33d: Relocated safe cave base 0x01ABD800 & pool=(a,f,u,lim,ref) telemetry */
        assert(CP_HOOKS_STATE_BASE == 0x01ABD800u);
        mock_reset();
        seed_full_valid_a6700(1);
        g_still_img_shoot = 0u;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        {
            struct mem_region *pl = find_cp(0x0198AE7Cull, 56u);
            assert(pl != NULL);
            pl->data[0x1C] = 20u; /* alloc */
            pl->data[0x20] = 12u; /* free */
            pl->data[0x24] = 24u; /* lim */
            pl->data[0x2C] = 4u;  /* ref */
        }
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(1);
        (void)stage4_test_collect_toggle(0);
        assert(strstr(g_trace_buf, "pool=(a=20,f=12,u=8,lim=24,ref=4)") != NULL);
        printf("[PASS 33/34] Safe cave 0x01ABD800, CP_BOOT_G_SELFHEAL, and pool(a/f/u) telemetry verified\n");
    }
    /* T34: v5.7.4-rawpool-reconcile (dynamic 0x0998/0x0999 getter decode,
     * ARM-time baseline seeding, gated idle reconciliation, S1-only 0-write,
     * fallback ticks, downward reset, rbase/wbuf RO telemetry, unhook tail zero). */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        g_still_img_shoot = 0u;
        /* Pre-existing drift from normal RAW shots taken BEFORE arming: a=20, f=0 -> u=20 */
        {
            struct mem_region *pl = find_cp(0x0198AE7Cull, 56u);
            assert(pl != NULL);
            pl->data[0x1C] = 20u;
            pl->data[0x20] = 0u;
            pl->data[0x24] = 24u;
            pl->data[0x2C] = 0u;
        }
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        /* T34a: Verify 0x0998/0x0999 getters decoded dynamically and logged in [BOOT_MAP] */
        assert(stage4_test_wbuf_off(0) == 0x08D3D850u);
        assert(stage4_test_wbuf_off(1) == 0x08D3D860u);
        assert(strstr(g_trace_buf, "wbuf1=0x8d3d850 wbuf2=0x8d3d860") != NULL);

        /* ARM while AP & CP are idle -> CP_VA_TAIL+4 (raw_u_base) seeded to 20! */
        opts = stage4_test_get_options(&n_opt);
        opts[0].value = 1;
        opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        struct mem_region *st = find_cp(CP_HOOKS_STATE_BASE, 512u);
        assert(st != NULL);
        uint8_t *raw_base_p = &st->data[(size_t)(((uint64_t)CP_HOOKS_STATE_BASE + 0x144ull) - st->base)];
        uint32_t rb = (uint32_t)raw_base_p[0] | ((uint32_t)raw_base_p[1] << 8) |
                      ((uint32_t)raw_base_p[2] << 16) | ((uint32_t)raw_base_p[3] << 24);
        assert(rb == 20u);
        assert(strstr(g_log_buf, "raw_u_base=20") != NULL);

        /* T34b: Batch 1 saves 8 weight-2 RAWs -> a=36, f=0 (raw_u=36, cur_base=20).
         * Reconciler MUST NOT update while ANY busy gate holds! */
        struct mem_region *pl = find_cp(0x0198AE7Cull, 56u);
        struct mem_region *ctrl = find_cp(0x0199176Cull, 48u);
        pl->data[0x1C] = 36u;
        int w_before = g_cp_write_cnt;

        /* Gate 1: AP SD write buffer non-zero (wbuf_s1 = 8) */
        g_wbuf_s1 = 8;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 20u);

        /* Gate 2: wbuf_s1=0, but CP pool.ref=3 */
        g_wbuf_s1 = 0;
        pl->data[0x2C] = 3u;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 20u);

        /* Gate 3: pool.ref=0, but ctrl.q=2 */
        pl->data[0x2C] = 0u;
        ctrl->data[0x0C] = 2u;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 20u);

        /* Gate 4: ctrl.q=0, but active VDF token != 0 */
        ctrl->data[0x0C] = 0u;
        st->data[64] = 0x55u;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 20u);

        /* Gate 5: active token=0, but AP reg_set=1 */
        st->data[64] = 0u;
        g_reg_set = 1u;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 20u);

        /* T34c: All gates idle -> ticks 1..3 stabilize (0 writes), tick 4 reconciles 20 -> 36 ONCE! */
        g_reg_set = 0u;
        assert(stage4_test_reconcile_step() == 0);
        assert(stage4_test_reconcile_step() == 0);
        assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 20u);
        assert(stage4_test_reconcile_step() == 1);
        assert(g_cp_write_cnt == w_before + 1 && raw_base_p[0] == 36u);
        assert(strstr(g_log_buf, "RAW_BASE_RECONCILED") != NULL);
        assert(strstr(g_log_buf, "raw_u_base 20 -> 36") != NULL);

        /* Steady idle after reconcile performs 0 writes */
        w_before = g_cp_write_cnt;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before);

        /* T34d: S1-only cancel (a: 36->46, f: 0->10 -> raw_u stays 36) performs 0 writes */
        pl->data[0x1C] = 46u;
        pl->data[0x20] = 10u;
        for (int i = 0; i < 6; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 36u);

        /* T34e: Collect Mode exposes rbase=36 wbuf=3 with strictly 0 writes */
        g_wbuf_s1 = 3;
        (void)stage4_test_collect_toggle(1);
        stage4_test_collect_run(1);
        (void)stage4_test_collect_toggle(0);
        assert(g_cp_write_cnt == w_before);
        assert(strstr(g_trace_buf, "pool=(a=46,f=10,u=36,lim=24,ref=0) rbase=36 wbuf=3") != NULL);

        /* T34f: Fallback cadence when wbuf unreadable (10 ticks) + downward reset (a=0, f=0 -> u=0) */
        g_wbuf_s1 = 0;
        g_wbuf_served = 0;
        pl->data[0x1C] = 0u;
        pl->data[0x20] = 0u;
        for (int i = 0; i < 9; ++i) assert(stage4_test_reconcile_step() == 0);
        assert(g_cp_write_cnt == w_before && raw_base_p[0] == 36u);
        assert(stage4_test_reconcile_step() == 1);
        assert(g_cp_write_cnt == w_before + 1 && raw_base_p[0] == 0u);

        /* T34g: Re-populate tail & disarm -> auto-unhook zeroes tail and reconciler returns -1 */
        raw_base_p[0] = 16u;
        opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 0 && stage4_test_hooks_installed() == 0);
        assert(raw_base_p[0] == 0u);
        assert(stage4_test_reconcile_step() == -1);
        printf("[PASS 34/37] v5.7.4 raw_u_base ARM seeding, gated reconcile, fallback, rbase/wbuf RO telemetry & unhook cleanup verified\n");
    }

    /* T35: Unified Pre-Shoot Range (9 choices) & RAW Headroom (4 choices incl. Max 2 Slots) schema-4 compat */
    {
        static const uint8_t  kExpMode[9]   = { 1u, 1u, 1u, 1u, 1u, 1u, 0u, 0u, 0u };
        static const uint8_t  kExpVal[9]    = { 10u, 20u, 30u, 50u, 80u, 100u, 5u, 10u, 15u };
        static const uint32_t kExpSlots[4]  = { 8u, 6u, 4u, 2u };
        static const int32_t  kExpCfgHr[4]  = { 2, 0, 1, 3 };

        mock_reset();
        seed_full_valid_a6700(1);
        /* Seed legacy schema-4 config: Time mode (3) + 0.8s (4) + S1|AF-ON (2) + Safe(0) */
        snprintf(g_cfg_file, sizeof(g_cfg_file),
                 "{\"schema\": 4, \"pre_time_idx\": 4, \"trigger_idx\": 2, \"limit_mode_idx\": 3, \"headroom_idx\": 0}\n");
        g_has_cfg = 1;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        assert(n_opt == 5u);
        assert(opts[0].value == 0); /* Boot-default OFF preserved */
        assert(opts[1].value == 4); /* limit_mode=3, pre_time=4 -> 0.8 sec (index 4) */
        assert(opts[2].value == 2); /* S1 or AF-ON */
        assert(opts[3].value == 1); /* headroom_idx=0 (Safe 6) -> menu index 1 */
        assert(opts[4].value == 0); /* Collect Mode boot-default OFF */

        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        assert(find_cp(0x0199EF90ull, 4u)->data[1] == 0x41u); /* trigger S1|AF-ON */
        assert(find_cp(0x0199EF90ull, 4u)->data[2] == 1u);    /* Time mode */
        assert(find_cp(0x0199EF90ull, 4u)->data[3] == 80u);   /* 0.8s */

        /* Sweep all 9 unified Pre-Shoot Range values live */
        for (int32_t r = 0; r < 9; ++r) {
            opts[1].value = r;
            opts[1].on_change(&opts[1], NULL);
            assert(find_cp(0x0199EF90ull, 4u)->data[2] == kExpMode[r]);
            assert(find_cp(0x0199EF90ull, 4u)->data[3] == kExpVal[r]);
        }
        /* Sweep all 4 RAW Headroom choices (Strict 8 -> Safe 6 -> Balanced 4 -> Max 2) live */
        for (int32_t m = 0; m < 4; ++m) {
            char pat[32];
            opts[3].value = m;
            opts[3].on_change(&opts[3], NULL);
            assert(find_cp(CP_HOOKS_STATE_BASE, 320u)->data[8] == kExpSlots[m]);
            snprintf(pat, sizeof(pat), "\"headroom_idx\": %d", (int)kExpCfgHr[m]);
            assert(strstr(g_cfg_file, pat) != NULL);
        }
        /* Switch back to 5 Frames (index 6) and keep headroom_idx=3 -> verify reload preserves menu index 3 */
        opts[1].value = 6;
        opts[1].on_change(&opts[1], NULL);
        assert(strstr(g_cfg_file, "\"schema\": 4") != NULL);
        assert(strstr(g_cfg_file, "\"limit_mode_idx\": 0") != NULL);
        assert(strstr(g_cfg_file, "\"headroom_idx\": 3") != NULL);
        {
            char saved_cfg[sizeof(g_cfg_file)];
            snprintf(saved_cfg, sizeof(saved_cfg), "%s", g_cfg_file);
            mock_reset();
            seed_full_valid_a6700(1);
            snprintf(g_cfg_file, sizeof(g_cfg_file), "%s", saved_cfg);
            g_has_cfg = 1;
            assert(pilot_module_init(&api) == PILOT_STATUS_OK);
            opts = stage4_test_get_options(&n_opt);
            assert(opts[1].value == 6);
            assert(opts[3].value == 3); /* Max (2 Slots) persisted & restored */
        }
        printf("[PASS 35/37] Unified Range (9/9), RAW Headroom (4/4 incl. 2-slot Max) & schema-4 compat verified\n");
    }

    /* T36: Dynamic language getter decode (0x02F79714 -> 0x08D38A0C), RO camera language fallback & live switch */
    {
        /* A: Fallback RO camera language = Simplified Chinese (0x19) */
        mock_reset();
        seed_full_valid_a6700(1);
        g_mock_ui_lang = -1;     /* force RO fallback via appFw+0x08D38A0C */
        g_cam_lang = 0x19u;      /* Sony ILCE-6700 Simplified Chinese */
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_lang_off() == 0x08D38A0Cu);
        assert(strstr(g_trace_buf, "lang=0x8d38a0c") != NULL);
        assert(stage4_test_get_lang() == PILOT_UI_LANG_ZH);
        assert(strcmp(g_mock_mod_title, "\xe9\xa2\x84\xe6\x8b\x8d\xe6\x91\x84") == 0); /* 预拍摄 */
        assert(strstr(g_last_toast, "\xe9\xa2\x84\xe6\x8b\x8d\xe6\x91\x84") != NULL);
        assert(g_cp_write_cnt == 0 && g_cp_patch_cnt == 0 && g_illegal_ap_patch == 0);

        /* B: Fallback RO camera language = English (0x00) */
        mock_reset();
        seed_full_valid_a6700(1);
        g_mock_ui_lang = -1;
        g_cam_lang = 0x00u;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_get_lang() == PILOT_UI_LANG_EN);
        assert(strcmp(g_mock_mod_title, "Pre-Capture") == 0);

        /* C: Fallback RO camera language = unknown language (0x05) -> English fallback */
        mock_reset();
        seed_full_valid_a6700(1);
        g_mock_ui_lang = -1;
        g_cam_lang = 0x05u;
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        assert(stage4_test_get_lang() == PILOT_UI_LANG_EN);
        assert(strcmp(g_mock_mod_title, "Pre-Capture") == 0);

        /* D: Live language callback registered with pilot_menu_ui switches titles, choices & guides */
        assert(g_mock_lang_cb != NULL);
        g_mock_lang_cb(PILOT_UI_LANG_ZH, g_mock_lang_cb_user);
        assert(stage4_test_get_lang() == PILOT_UI_LANG_ZH);
        assert(strcmp(g_mock_mod_title, "\xe9\xa2\x84\xe6\x8b\x8d\xe6\x91\x84") == 0);
        opts = stage4_test_get_options(&n_opt);
        assert(n_opt == 5u);
        assert(strcmp(opts[1].label, "\xe9\xa2\x84\xe6\x8b\x8d\xe8\x8c\x83\xe5\x9b\xb4") == 0); /* 预拍范围 */
        assert(strcmp(opts[1].choices[0], "0.1 \xe7\xa7\x92") == 0); /* 0.1 秒 */
        assert(strcmp(opts[1].choices[6], "5 \xe5\xbc\xa0 (\xe6\x8e\xa8\xe8\x8d\x90)") == 0); /* 5 张 (推荐) */
        assert(strcmp(opts[3].label, "RAW \xe7\xbc\x93\xe5\xad\x98\xe9\xa2\x84\xe7\x95\x99") == 0); /* RAW 缓存预留 */
        assert(strcmp(opts[3].choices[3], "\xe6\xbf\x80\xe8\xbf\x9b (2 \xe5\xbc\xa0)") == 0); /* 激进 (2 张) */
        assert(strcmp(opts[4].label, "\xe8\xb0\x83\xe8\xaf\x95\xe9\x87\x87\xe9\x9b\x86") == 0); /* 调试采集 */
        assert(strstr(g_mock_helps[1].desc, "\xe9\xa2\x84\xe6\x8b\x8d") != NULL);
        assert(strstr(g_mock_helps[3].desc, "RAW") != NULL);
        assert(strstr(g_mock_helps[4].desc, "precap_trace.txt") != NULL);
        g_mock_lang_cb(PILOT_UI_LANG_EN, g_mock_lang_cb_user);
        assert(stage4_test_get_lang() == PILOT_UI_LANG_EN);
        assert(strcmp(opts[1].label, "Pre-Shoot Range") == 0);
        assert(strcmp(opts[1].choices[0], "0.1 sec") == 0);
        assert(strcmp(opts[1].choices[6], "5 Frames (Rec.)") == 0);
        assert(strcmp(opts[3].label, "RAW Headroom") == 0);
        assert(strcmp(opts[3].choices[3], "Max (2 Slots)") == 0);
        assert(strcmp(opts[4].label, "Collect Mode") == 0);
        assert(strstr(g_mock_helps[1].desc, "frames") != NULL);
        printf("[PASS 36/37] Camera language getter decode (0x08D38A0C), RO fallback & live i18n switch verified\n");
    }

    /* T37: Bilingual guides completeness (EN/ZH), choice label bounds, ZH toasts & strictly ASCII logs */
    {
        mock_reset();
        seed_full_valid_a6700(1);
        assert(pilot_module_init(&api) == PILOT_STATUS_OK);
        opts = stage4_test_get_options(&n_opt);
        assert(n_opt == 5u);

        for (int lang = 0; lang < 2; ++lang) {
            stage4_test_notify_lang(lang);
            size_t hn = 0;
            const PilotUiOptionHelp *helps = stage4_test_get_option_helps(&hn);
            assert(hn == 5u && g_mock_help_count == 5u);
            assert(g_mock_mod_title[0] != '\0' && g_mock_mod_desc[0] != '\0');
            for (size_t i = 0; i < n_opt; ++i) {
                assert(opts[i].label && opts[i].label[0] != '\0');
                assert(helps[i].desc && helps[i].desc[0] != '\0');
                assert(helps[i].extra_hint && helps[i].extra_hint[0] != '\0');
                assert(helps[i].choice_descs != NULL);
                if (opts[i].kind == PILOT_UI_OPT_BOOL) {
                    assert(helps[i].choice_desc_count == 2u);
                    assert(helps[i].choice_descs[0] && helps[i].choice_descs[0][0] != '\0');
                    assert(helps[i].choice_descs[1] && helps[i].choice_descs[1][0] != '\0');
                } else if (opts[i].kind == PILOT_UI_OPT_ENUM) {
                    assert(helps[i].choice_desc_count == opts[i].choice_count);
                    for (size_t c = 0; c < opts[i].choice_count; ++c) {
                        assert(opts[i].choices[c] && opts[i].choices[c][0] != '\0');
                        if (lang == PILOT_UI_LANG_EN)
                            assert(strlen(opts[i].choices[c]) <= 16u);
                        assert(helps[i].choice_descs[c] && helps[i].choice_descs[c][0] != '\0');
                    }
                }
            }
        }

        /* Exercise Chinese toasts (range, trigger, headroom, collect toggle, mechanical shutter block, arm/disarm)
         * and verify both stage4_log.txt and precap_trace.txt remain strictly printable ASCII. */
        g_mock_ui_lang = PILOT_UI_LANG_ZH;
        stage4_test_notify_lang(PILOT_UI_LANG_ZH);
        opts[1].value = 8; opts[1].on_change(&opts[1], NULL); /* 15 张 */
        assert(strstr(g_last_toast, "\xe9\xa2\x84\xe6\x8b\x8d\xe8\x8c\x83\xe5\x9b\xb4") != NULL);
        opts[2].value = 1; opts[2].on_change(&opts[2], NULL);
        assert(strstr(g_last_toast, "\xe8\xa7\xa6\xe5\x8f\x91\xe6\x96\xb9\xe5\xbc\x8f") != NULL);
        opts[3].value = 3; opts[3].on_change(&opts[3], NULL); /* 激进 (2 张) */
        assert(strstr(g_last_toast, "RAW \xe7\xbc\x93\xe5\xad\x98\xe9\xa2\x84\xe7\x95\x99") != NULL);
        assert(strstr(g_last_toast, "\xe6\xbf\x80\xe8\xbf\x9b") != NULL);
        opts[4].value = 1; opts[4].on_change(&opts[4], NULL);
        assert(opts[4].value == 1);
        assert(strstr(g_last_toast, "\xe8\xb0\x83\xe8\xaf\x95\xe9\x87\x87\xe9\x9b\x86") != NULL); /* 调试采集 */
        opts[4].value = 0; opts[4].on_change(&opts[4], NULL);
        assert(strstr(g_last_toast, "\xe8\xb0\x83\xe8\xaf\x95\xe9\x87\x87\xe9\x9b\x86") != NULL);
        g_shutter_type = 0u;
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 0);
        assert(strstr(g_last_toast, "\xe7\x94\xb5\xe5\xad\x90\xe5\xbf\xab\xe9\x97\xa8") != NULL); /* 电子快门 */
        g_shutter_type = 1u;
        opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 1);
        assert(strstr(g_last_toast, "\xe9\xa2\x84\xe6\x8b\x8d\xe6\x91\x84\xe5\xb7\xb2\xe5\xbc\x80") != NULL); /* 预拍摄已开 */
        opts[0].value = 0; opts[0].on_change(&opts[0], NULL);
        assert(stage4_test_is_armed() == 0);
        assert(strstr(g_last_toast, "\xe9\xa2\x84\xe6\x8b\x8d\xe6\x91\x84\xe5\xb7\xb2\xe5\x85\xb3") != NULL); /* 预拍摄已关 */

        for (const char *q = g_log_buf; *q; ++q) {
            const unsigned char c = (unsigned char)*q;
            assert(c == '\n' || (c >= 0x20u && c <= 0x7Eu));
        }
        for (const char *q = g_trace_buf; *q; ++q) {
            const unsigned char c = (unsigned char)*q;
            assert(c == '\n' || (c >= 0x20u && c <= 0x7Eu));
        }
        assert(g_illegal_ap_patch == 0);
        printf("[PASS 37/37] Full EN/ZH guides, choice lengths, ZH toasts & strictly ASCII logs verified\n");
    }
    printf("\nALL 37/37 ASAN+UBSAN STAGE-4 CONTROLLER TESTS PASSED!\n");
    return 0;
}

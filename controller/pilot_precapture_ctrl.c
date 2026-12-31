/*
 * Sony ILCE-6700 (Ver.2.00) Pre-Capture Stage-4 Controlled Module (Pilot ABI 2)
 *
 * SAFETY CONTRACT (Stage 4):
 *   - 0 flash writes; 0 AP firmware patches (NEVER invokes api->memory_patch).
 *   - Requires Pilot CP UIPC v4 base installed (verified read-only at 0x004A7E52
 *     & 0x00C12D68 before any write). Fails closed with 0 writes if absent.
 *   - Boot defaults to OFF. A saved body mode may arm after startup self-test
 *     and after native still capture is ready.
 *   - Fail-Closed startup self-test:
 *       * AP 9/9 anchors byte-exact;
 *       * CP core 4/4 + 4 hook-site anchors (stock or exact Stage-4 patch);
 *       * CP UIPC v4 base present (2/2 windows);
 *       * Code slot 0x00551200 in CP .text (2640 B max, v5.7.2 layout) stock or exact Stage-4 blob;
 *       * Data cave 0x01ABD800 (320 B, dead UART bk .bss) all-zero or exact magic "PRC4".
 *   - Strict arming order (Data state -> Code cave -> 4 branch hooks
 *     [raw_pressure -> lamp_filter -> vdf_token -> prequeue] -> G+0xF0..0xF3 last), with exact
 *     reverse rollback on any failure.
 *   - Safe OFF: immediately clears G+0xF0..0xF3 even while queue drains (keeps
 *     hooks armed so in-flight kind==2 frames complete without double VDF).
 *   - Explicit "Unhook CP RAM": verifies idle queue + 0 active VDF tokens, then
 *     restores all 4-byte stock instructions in reverse order and zeroes caves.
 */

#define _GNU_SOURCE
#include "../include/pilot.h"
#include "../include/pilot_ui.h"
#include "../capture-hooks/cp_hooks_a6700.h"
#include "../capture-hooks/cp_backup_guard_a6700.h"

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>

/* v5.4.2: the blob tail is a scratch that is never executed; a code-range write
 * is the only thing that wakes the blocking UIPC receive loop, so AP knocks. */
/* The scratch word is declared by the blob (`cp_ping_slot`). It must stay in
 * sync with the layout, so arming verifies it reads back as zero and fails
 * closed otherwise instead of silently writing into executed code. */
#define FIX_PING_ADDR      0x0055151Cull
struct ap_batch_view {
    uint64_t registered;
    int64_t notified;
    uint64_t current, end_current, node, end_node;
    uint32_t type;
    int valid;
};

static void read_ap_batch_view(const PilotApi *api, uintptr_t base, struct ap_batch_view *out);
static void ap_view_debug_reset(void);
static struct {
    uint64_t last_reg;
    uint64_t last_cur;
    unsigned stable;
    uint32_t gen;
    unsigned long long ready_ms;
    int published;
    int done;
    uint64_t drop_reg;   /* batch dropped by timeout: descriptor address + count */
    uint64_t drop_cur;
    unsigned long long last_ping_ms;
    uint32_t ping_tick;
    int pending;      /* session closed, count still owed */
    int deferred;     /* fix sites kept until the count is published */
} g_fix;



/* v5.4.7: no ping scratch any more, so the cave must match the blob exactly. */
static int cave_is_blob(const uint8_t *cave)
{
    return memcmp(cave, CP_HOOKS_A6700_BLOB, CP_HOOKS_CODE_SIZE) == 0;
}

static int fix_sites_install(const PilotApi *api, uint32_t init_lamp_cnt,
                             uint32_t init_raw_u_base, char *out, size_t cap);
static int fix_sites_restore(const PilotApi *api, char *out, size_t cap);
#include <time.h>
#include <unistd.h>

#define STAGE4_VERSION        "stage4-precap-v5.9.0"
#define MODULE_UI_NAME        "pilot_precapture_ctrl.so"
#define CONFIG_FILE_NAME      "config.json"
#define LOG_FILE_NAME         "stage4_log.txt"
#define LOG_PREVIOUS_NAME     "stage4_log.prev.txt"
#define TRACE_FILE_NAME       "precap_trace.txt"
#define TRACE_PREVIOUS_NAME   "precap_trace.prev.txt"
#define KILL_SWITCH_FILE      "SAFE_STOP"

/* Upper bound on one trace file. A collect session left running for hours would
 * otherwise grow without limit; the cap is announced in the file itself. */
#define TRACE_BYTE_CAP        (512u * 1024u)
/* Both legacy files fit within this limit when written by one session. */
#define LOG_ARCHIVE_CAP       (TRACE_BYTE_CAP + 1024u)

#define MAX_LOG_LINES         1200u
#define COLLECT_SAMPLE_MS       100u  /* collector poll period */
#define COLLECT_MAX_EVENTS      6000u /* per-session safety cap (change events) */
#define COLLECT_MAX_CONSEC_ERR  10u
#define POOL_WARN_REFCNT        18u
#define COLLECT_PLAY_MAX_EVENTS 512u

/* Background RAW-pool baseline reconciler (armed-only; works with Collect Mode ON or OFF). */
#define RAW_RECONCILE_POLL_MS        250u
#define RAW_RECONCILE_IDLE_TICKS     4u   /* 1.0 s stable idle when AP wbuf is readable */
#define RAW_RECONCILE_FALLBACK_TICKS 10u  /* 2.5 s fallback when AP wbuf is unreadable */

/* --- The PLAY gate (appFw+0x0220DC0C), read-only ---------------------------
 *
 * The play handler decides "此功能被禁止" from exactly the values below, in this
 * order, before it does anything else:
 *
 *   g1  ldr w  ; == 1  -> refuse        g5  ldr w ; 1 -> refuse, 0 -> proceed
 *   g2  ldr w  ; == 1  -> refuse        g6  ldr w ; == 1 -> refuse
 *   g3  ldrb   ; != 0  -> refuse        g7  ldrb ; != 0 -> excluded path
 *   g4  ldr w  ; == 1  -> refuse
 *
 * Each address is resolved at boot by decoding the accessor the handler calls
 * (see decode_prop_getter), so the probe follows the firmware instead of a
 * hand-written .bss constant. The literals are only a fallback. This replaces
 * the earlier name-derived field list, whose naming was not independently
 * verified; see reports/2026-11-29-play-gate-addr-fix/.
 */
#define PLAY_GATE_COUNT 7u

struct play_gate_input {
    const char *label;
    uintptr_t accessor;   /* appFw-relative accessor address called by the gate */
    uintptr_t fallback;   /* link-time storage address if decoding is unavailable */
    uint8_t size;          /* 4 = ldr w, 1 = ldrb */
    uint8_t blocks_when_nz;/* 1: nonzero refuses; 0: refuses when == blocks_eq */
    uint32_t blocks_eq;
};

#define APPFW_MEMORY_S1_OFF 0x08D7E0A0u /* Native LOCK/S1, property 0x1003 */
#define APPFW_MEMORY_S2_OFF 0x08D7E0DCu /* Native full-press, property 0x1006 */

/* Gate input indices. The order must match kPlayGate below. */
enum {
    GATE_SYSTEM_MODE = 0,
    GATE_AF_ON,
    GATE_G3,
    GATE_G4,
    GATE_STILL_IMG_SHOOT,
    GATE_STILL_SHOOT,
    GATE_INH_START_PLAY,
    GATE_KEY
};

static const struct play_gate_input kPlayGate[PLAY_GATE_COUNT + 1u] = {
    { "system_mode", 0x02F6F630u, 0x08D2E298u, 4u, 0u, 1u },
    { "af_on_state", 0x02F6F888u, 0x08D2E398u, 4u, 0u, 1u },
    { "g3", 0x02F73E08u, 0x08D356BCu, 1u, 1u, 0u },
    { "g4", 0x02F901E0u, 0x08D86EBCu, 4u, 0u, 1u },
    { "still_img_shoot", 0x02F6E668u, 0x08D2D058u, 4u, 0u, 1u },
    { "still_shoot", 0x02F6E690u, 0x08D2D068u, 4u, 0u, 1u },
    { "inh_start_play", 0x02F9A92Cu, 0x0E2EF818u, 1u, 1u, 0u },
    /* Not a gate input: the PLAY button state, used only to timestamp a press. */
    { "key", 0x02F88508u, 0x08D7E0B4u, 4u, 0u, 1u },
};

/* --- Root-cause watch set -------------------------------------------------
 *
 * The PLAY gate refuses when `inh_start_play` is non-zero. That byte is derived
 * by the model-state inhibit framework from exclusion factors; factor 0x78B is
 * driven by property 0x011C `db_resitration_state`, which the pre-capture path
 * leaves set because AP never receives the capture-completion side of the
 * session. Reconcile that property and the derived byte.
 *
 * The property's two storage slots are resolved at boot from the accessors that
 * the firmware's own setter calls, so no address here is taken on faith.
 */
#define PROP_DB_REG_ACCESSOR_SET 0x02F6EE88u
#define PROP_DB_REG_ACCESSOR_ACT 0x02F6EE9Cu
#define PROP_DB_REG_SET_FALLBACK 0x08D2D3A4u
#define PROP_DB_REG_ACT_FALLBACK 0x08D2D3A8u

/* How long after a successful clear to look for the framework re-deriving the
 * inhibit byte. Short enough to catch it in the same interaction, long enough
 * for one exclusion-evaluation pass to complete. */
#define PLAYFIX_RECHECK_DELAY_MS 800u
/* The PlayFix idle gate retries before refusing, so a transient capture does not
 * make the action unusable, while a genuinely busy pipeline still blocks. */
#define PLAYFIX_IDLE_RETRY_COUNT 4
#define PLAYFIX_IDLE_RETRY_MS    100u

/* ILCE-6700 Ver.2.00 still shutter. The native menu commits 0x04BD
 * through the model transaction at 0x02D2E204 (caller 0x0236D384).
 * The separate 0x04B2 transaction does not switch the still shutter. */
#define PROP_STILL_SHUTTER_ACCESSOR_SET 0x02F7680Cu
#define PROP_STILL_SHUTTER_ACCESSOR_ACT 0x02F76820u
#define PROP_STILL_SHUTTER_SET_FALLBACK 0x08D37388u
#define PROP_STILL_SHUTTER_ACT_FALLBACK 0x08D3738Cu
#define PROP_SHUTTER_TYPE_SET_FALLBACK  0x08D372D4u
#define APPFW_SHUTTER_MODEL_INIT       0x02D1B0BCu
#define APPFW_SHUTTER_MODEL_SET        0x02D2E204u
#define SHUTTER_MECHANICAL 0
#define SHUTTER_ELECTRONIC 1

static uintptr_t g_shutter_set_off = PROP_STILL_SHUTTER_SET_FALLBACK;
static uintptr_t g_shutter_act_off = PROP_STILL_SHUTTER_ACT_FALLBACK;
static int g_shutter_restore_pending; /* guarded by g_cp_lock */
static int g_shutter_owned_dial = -1; /* guarded by g_cp_lock */

/* 0x0998 / 0x0999: num_of_writing_buffer_images_slot1 / slot2 ({set} slots).
 * Non-zero while AP still holds saved RAW/JPEG buffers pending SD card write;
 * decoded dynamically from their appFw getter stubs with verified fallbacks. */
#define PROP_WRITING_BUF_S1_ACCESSOR 0x02F81938u
#define PROP_WRITING_BUF_S2_ACCESSOR 0x02F81960u
#define PROP_WRITING_BUF_S1_FALLBACK 0x08D3D850u
#define PROP_WRITING_BUF_S2_FALLBACK 0x08D3D860u

static uintptr_t g_wbuf_s1_off = PROP_WRITING_BUF_S1_FALLBACK;
static uintptr_t g_wbuf_s2_off = PROP_WRITING_BUF_S2_FALLBACK;

/* 0x0948: data_raw_buffer_free_total_num_mp ({set} slot): RAW pool units of saved photos
 * that were freed since boot. appFw blocks the next shot when
 * CP alloc - CP free - this value reaches the pool limit (0x02C67D30). */
#define PROP_RAW_FREED_ACCESSOR 0x02F80CB8u
#define PROP_RAW_FREED_FALLBACK 0x08D3D348u

static uintptr_t g_raw_freed_off = PROP_RAW_FREED_FALLBACK;

/* 0x05EA: setting_language ({set} slot, 32-bit enum). Read-only.
 * Verified on ILCE-6700 Ver.2.00: 0x00 = English, 0x19 = Simplified Chinese. */
#define PROP_LANG_ACCESSOR      0x02F79714u
#define PROP_LANG_FALLBACK      0x08D38A0Cu
#define SONY_LANG_ZH_SIMPLIFIED 0x19u

static uintptr_t g_lang_off = PROP_LANG_FALLBACK;

/* --- Burst-grouping watch set (READ ONLY) ---------------------------------
 *
 * Stock burst frames are shown as one group because the content record that AP
 * registers carries `content_grouping_type = CONTINUATION` plus a shared
 * `content_info_group_id`. Both are copied out of the content record at
 * registration time (appFw+0x2E05964 / 0x2E03A4C / 0x2E0291C all write ids
 * 0x013a and 0x0257 from the same struct), so grouping is decided when the
 * content is registered, not when it is displayed.
 *
 * Pre-capture frames come out scattered, so either grouping type is NONE for
 * them or the group id differs. These five values are sampled so one session
 * can tell which. Nothing here is ever written.
 */
struct group_field {
    const char *label;
    uintptr_t offset;   /* appFw-relative {set} slot */
    uint8_t size;
};
#define GROUP_FIELD_COUNT 7u
static const struct group_field kGroupFields[GROUP_FIELD_COUNT] = {
    { "gtype",  0x08D2D59Cu, 4u }, /* 0x013A content_grouping_type 0=NONE 1=CONTINUATION */
    { "gid",    0x08D33CE8u, 4u }, /* 0x0257 content_info_group_id */
    { "pcand",  0x08D2D484u, 4u }, /* 0x012A playback_candidate_of_cont_shooting_group */
    /* 0x0147 content_info_is_previsional_repair: content stored as provisional /
     * needing repair. This is the content-side marker of "registration not
     * finished", so a difference here between a stock burst and a pre-capture
     * burst would tie the two faults together. (group_number 0x02CF was dropped:
     * it reads a constant 2 and cannot discriminate.) */
    { "prov",   0x08D2DFA4u, 4u },
    { "disp",   0x08D3832Cu, 4u }, /* 0x0586 setting_display_group 0=ON 1=OFF */
    /* The two real gates of the playback grouping test (0x30dcb9c), corrected
     * 2026-11-30. An earlier build sampled 0x8d32e00 / 0x8d32e80, which turned
     * out to be phantoms from a missed accessor-chain step: 0x8d32e00 has zero
     * references in the whole image and 0x8d32e80 is actually 0x0207
     * face_detection. The genuine gates are 0x0262 display_group_expand and
     * 0x026A playback_slideshow_status, confirmed three ways (stub binding,
     * descriptor, slot layout). */
    { "dgexp",  0x08D33D98u, 4u }, /* 0x0262 display_group_expand (need != 0) */
    { "slideshow", 0x08D33E18u, 4u }, /* 0x026A playback_slideshow_status (need == 1) */
};

static const char *group_type_name(uint32_t v)
{
    switch (v) {
    case 0u: return "NONE";
    case 1u: return "CONTINUATION";
    case 2u: return "TIMELAPSE";
    case 3u: return "BRACKET";
    case 4u: return "INVALID";
    default: return "?";
    }
}

static uintptr_t g_play_gate_off[PLAY_GATE_COUNT + 1u];
static uintptr_t g_reg_set_off = PROP_DB_REG_SET_FALLBACK;
static uintptr_t g_reg_act_off = PROP_DB_REG_ACT_FALLBACK;


static uint32_t rd_u32_le(const uint8_t *b, size_t off);

static void init_play_field_offsets(void)
{
    for (size_t i = 0; i <= PLAY_GATE_COUNT; ++i)
        g_play_gate_off[i] = kPlayGate[i].fallback;
    g_reg_set_off = PROP_DB_REG_SET_FALLBACK;
    g_reg_act_off = PROP_DB_REG_ACT_FALLBACK;
    g_wbuf_s1_off = PROP_WRITING_BUF_S1_FALLBACK;
    g_wbuf_s2_off = PROP_WRITING_BUF_S2_FALLBACK;
    g_raw_freed_off = PROP_RAW_FREED_FALLBACK;
    g_lang_off = PROP_LANG_FALLBACK;
}

/* True when the value at this gate input makes the handler refuse playback. */
static int play_gate_blocks(size_t i, const uint8_t *bytes)
{
    if (kPlayGate[i].size == 1u)
        return kPlayGate[i].blocks_when_nz ? (bytes[0] != 0u) : 0;
    const uint32_t v = rd_u32_le(bytes, 0u);
    return kPlayGate[i].blocks_when_nz ? (v != 0u) : (v == kPlayGate[i].blocks_eq);
}

/* One sample covers the 7 gate inputs, the PLAY key, and the two slots of the
 * registration property the pre-capture path leaves stuck. Keeping them in a
 * single poll means a printed line can never mix two different instants. */
#define PLAY_FIELD_REG_SET  (PLAY_GATE_COUNT + 1u)
#define PLAY_FIELD_REG_ACT  (PLAY_GATE_COUNT + 2u)
#define PLAY_FIELD_COUNT    (PLAY_GATE_COUNT + 3u)

static uintptr_t play_field_off(size_t i)
{
    if (i < PLAY_GATE_COUNT)
        return g_play_gate_off[i];
    if (i == GATE_KEY)
        return g_play_gate_off[GATE_KEY];
    return (i == PLAY_FIELD_REG_SET) ? g_reg_set_off : g_reg_act_off;
}

static uint8_t play_field_size(size_t i)
{
    return (i < PLAY_GATE_COUNT) ? kPlayGate[i].size : 4u;
}

static const char *play_field_label(size_t i)
{
    if (i < PLAY_GATE_COUNT)
        return kPlayGate[i].label;
    if (i == GATE_KEY)
        return kPlayGate[GATE_KEY].label;
    return (i == PLAY_FIELD_REG_SET) ? "reg_set" : "reg_act";
}

/* Render a blocking bitmask as the gate names that are refusing, so a log line
 * is readable without a lookup table. */
static void describe_blocking(uint32_t mask, char *out, size_t cap)
{
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < PLAY_GATE_COUNT; ++i) {
        if (!(mask & (1u << i)))
            continue;
        used += (size_t)snprintf(out + used, cap - used, "%s%s",
                                 used ? "," : "", kPlayGate[i].label);
        if (used >= cap)
            return;
    }
    if (used == 0u)
        snprintf(out, cap, "none");
}

/* The native exclusion evaluator reads the active selector at record +8
 * (appFw+0x02CA68BC). These are the 0x1D88 factors and blocking values from
 * its exclusion island list at appFw+0x05209CB8 on A6700 Ver.2.00. */
#define AP_EXCLUSION_ACTIVE_OFF 0x08D0E450u
#define AP_EXCLUSION_STRIDE     24u
static const struct {
    const char *label;
    uint16_t selector;
    uint16_t inhibited_value;
} kPlayFactors[] = {
    { "usb_streaming",             0x066u, 0x0ECAu },
    { "network_streaming",         0x076u, 0x0EFFu },
    { "movie_recording",           0x07Fu, 0x0F48u },
    { "still_shooting",            0x144u, 0x1400u },
    { "movie_writing_1",           0x226u, 0x22E9u },
    { "movie_writing_2",           0x22Au, 0x22F2u },
    { "movie_self_timer",          0x4BCu, 0x334Fu },
    { "pseudo_content_slot_1",     0x6F9u, 0x4031u },
    { "pseudo_content_slot_2",     0x6FAu, 0x4035u },
    { "encoding_without_media",    0x6FDu, 0x403Fu },
    { "unsupported_media_1",       0x6FEu, 0x4043u },
    { "unsupported_media_2",       0x6FFu, 0x4047u },
    { "formatting_slot_1",         0x706u, 0x405Eu },
    { "formatting_slot_2",         0x707u, 0x4061u },
    { "encoding_pc_remote",        0x70Eu, 0x4072u },
    { "save_destination_pc_remote", 0x732u, 0x4115u },
    { "db_registering",            0x78Bu, 0x42A2u },
    { "capture_play",              0x78Cu, 0x42A3u },
    { "ee_start_disabled",         0x78Du, 0x42A6u },
    { "save_destination_phone",    0x795u, 0x42D1u },
    { "media_error_slot_1",        0x79Du, 0x42F3u },
    { "media_error_slot_2",        0x79Eu, 0x42F6u },
    { "index_play_writing_slot_1",  0x8F8u, 0x4B60u },
    { "index_play_writing_slot_2",  0x8F9u, 0x4B64u },
};

#define CP_STATE_TOTAL_BYTES  320u   /* 64 B header + 32 * 8 B VDF token ring */
#define CP_STATE_HDR_BYTES    64u
#define CP_TOKEN_RING_OFFSET  64u
#define CP_TOKEN_SLOTS        32u

/* --- A6700 Ver.2.00 AP anchors (appFw.so relative offsets) --- */
struct ap_anchor {
    const char *name;
    uintptr_t offset;
    uint8_t expected[8];
};

static const struct ap_anchor kApAnchors[] = {
    { "bridge_setting",    0x034EA330u, { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 } },
    { "bridge_shooting",   0x034EA338u, { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 } },
    { "native_send",       0x034F2360u, { 0xfd,0x7b,0xb6,0xa9,0xfd,0x03,0x00,0x91 } },
    { "model_lock",        0x03137990u, { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 } },
    { "model_unlock",      0x0313759Cu, { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 } },
    { "setting_getter",    0x02F7653Cu, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
    { "time_getter",       0x02F76564u, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
    { "trigger_getter",    0x02F7658Cu, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
    { "prohibited_getter", 0x02F979E0u, { 0x40,0xec,0x02,0xf0,0x00,0x60,0x3e,0x91 } },
    { "play_inhibit",      0x02F9A92Cu, { 0x01,0x10,0x99,0xd2,0x40,0xec,0x02,0x90 } },
};

/* --- A6700 Ver.2.00 CP core anchors (never patched by Stage 4) --- */
struct cp_anchor {
    const char *name;
    uint64_t va;
    uint8_t stock[8];
};

static const struct cp_anchor kCpCoreAnchors[] = {
    { "pid_4172",    0x008BF4B0ull, { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 } },
    { "pid_4173",    0x008BF4B4ull, { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf } },
    { "ts_dispatch", 0x0046E808ull, { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 } },
    { "kind2_resume",  0x0046A0F2ull, { 0x00,0x28,0x46,0xf2,0xf0,0x60,0x18,0xbf } },
};

/* --- Stage 4 CP RAM hook sites (installed in order, removed in reverse) --- */
#define CP_HOOK_SITE_COUNT 9u
#define CP_HOOK_ALL_MASK   ((1u << CP_HOOK_SITE_COUNT) - 1u)

struct cp_hook_site {
    const char *name;
    uint64_t va;
    uint8_t stock[4];
    uint8_t patch[4];
};

#define CP_WORD_BYTES(word) { (uint8_t)(word), (uint8_t)((word) >> 8u), \
    (uint8_t)((word) >> 16u), (uint8_t)((word) >> 24u) }

static const struct cp_hook_site kCpHookSites[CP_HOOK_SITE_COUNT] = {
    {
        "drive_start",
        (uint64_t)CP_HOOK_DRIVE_START_SITE,
        {
            (uint8_t)(CP_HOOK_DRIVE_START_STOCK & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_START_STOCK >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_START_STOCK >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_START_STOCK >> 24) & 0xFFu),
        },
        {
            (uint8_t)(CP_HOOK_DRIVE_START_PATCH & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_START_PATCH >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_START_PATCH >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_START_PATCH >> 24) & 0xFFu),
        },
    },
    {
        "drive_kind",
        (uint64_t)CP_HOOK_DRIVE_KIND_SITE,
        {
            (uint8_t)(CP_HOOK_DRIVE_KIND_STOCK & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_KIND_STOCK >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_KIND_STOCK >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_KIND_STOCK >> 24) & 0xFFu),
        },
        {
            (uint8_t)(CP_HOOK_DRIVE_KIND_PATCH & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_KIND_PATCH >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_KIND_PATCH >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_DRIVE_KIND_PATCH >> 24) & 0xFFu),
        },
    },
    {
        "drive_change", CP_HOOK_DRIVE_CHANGE_SITE,
        CP_WORD_BYTES(CP_HOOK_DRIVE_CHANGE_STOCK), CP_WORD_BYTES(CP_HOOK_DRIVE_CHANGE_PATCH),
    },
    {
        "timeshift_class", CP_HOOK_TS_CLASS_SITE,
        CP_WORD_BYTES(CP_HOOK_TS_CLASS_STOCK), CP_WORD_BYTES(CP_HOOK_TS_CLASS_PATCH),
    },
    {
        "shutter_switch", CP_HOOK_SHUTTER_SWITCH_SITE,
        CP_WORD_BYTES(CP_HOOK_SHUTTER_SWITCH_STOCK), CP_WORD_BYTES(CP_HOOK_SHUTTER_SWITCH_PATCH),
    },
    {
        "raw_pressure",
        (uint64_t)CP_HOOK_RAW_PRESSURE_SITE,
        {
            (uint8_t)(CP_HOOK_RAW_PRESSURE_STOCK & 0xFFu),
            (uint8_t)((CP_HOOK_RAW_PRESSURE_STOCK >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_RAW_PRESSURE_STOCK >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_RAW_PRESSURE_STOCK >> 24) & 0xFFu),
        },
        {
            (uint8_t)(CP_HOOK_RAW_PRESSURE_PATCH & 0xFFu),
            (uint8_t)((CP_HOOK_RAW_PRESSURE_PATCH >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_RAW_PRESSURE_PATCH >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_RAW_PRESSURE_PATCH >> 24) & 0xFFu),
        },
    },
    {
        "lamp_filter",
        (uint64_t)CP_HOOK_LAMP_FILTER_SITE,
        {
            (uint8_t)(CP_HOOK_LAMP_FILTER_STOCK & 0xFFu),
            (uint8_t)((CP_HOOK_LAMP_FILTER_STOCK >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_LAMP_FILTER_STOCK >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_LAMP_FILTER_STOCK >> 24) & 0xFFu),
        },
        {
            (uint8_t)(CP_HOOK_LAMP_FILTER_PATCH & 0xFFu),
            (uint8_t)((CP_HOOK_LAMP_FILTER_PATCH >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_LAMP_FILTER_PATCH >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_LAMP_FILTER_PATCH >> 24) & 0xFFu),
        },
    },
    {
        "vdf_token",
        (uint64_t)CP_HOOK_VDF_TOKEN_SITE,
        {
            (uint8_t)(CP_HOOK_VDF_TOKEN_STOCK & 0xFFu),
            (uint8_t)((CP_HOOK_VDF_TOKEN_STOCK >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_VDF_TOKEN_STOCK >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_VDF_TOKEN_STOCK >> 24) & 0xFFu),
        },
        {
            (uint8_t)(CP_HOOK_VDF_TOKEN_PATCH & 0xFFu),
            (uint8_t)((CP_HOOK_VDF_TOKEN_PATCH >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_VDF_TOKEN_PATCH >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_VDF_TOKEN_PATCH >> 24) & 0xFFu),
        },
    },
    {
        "prequeue",
        (uint64_t)CP_HOOK_PREQUEUE_SITE,
        {
            (uint8_t)(CP_HOOK_PREQUEUE_STOCK & 0xFFu),
            (uint8_t)((CP_HOOK_PREQUEUE_STOCK >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_PREQUEUE_STOCK >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_PREQUEUE_STOCK >> 24) & 0xFFu),
        },
        {
            (uint8_t)(CP_HOOK_PREQUEUE_PATCH & 0xFFu),
            (uint8_t)((CP_HOOK_PREQUEUE_PATCH >> 8) & 0xFFu),
            (uint8_t)((CP_HOOK_PREQUEUE_PATCH >> 16) & 0xFFu),
            (uint8_t)((CP_HOOK_PREQUEUE_PATCH >> 24) & 0xFFu),
        },
    },
};

/* CP UIPC v4 base verification signatures (from patch.cp.a6700.json) */
#define CP_VA_UIPC_HOOK_SITE    0x004A7E52ull
#define CP_VA_UIPC_HANDLER      0x00C12D68ull
static const uint8_t kUipcHookPatched[4] = { 0x6au, 0xf3u, 0x89u, 0xb7u };
static const uint8_t kUipcHandlerHead[8] = { 0x30u, 0x78u, 0x7eu, 0x28u, 0x04u, 0xd0u, 0x08u, 0xb1u };

/* CP telemetry & control addresses */
#define CP_VA_READY_PROBE       0x0199ECBCull
#define CP_VA_CTX_CAP_MODE      0x016844A0ull
#define CP_VA_FRAME_MODE_SOURCE 0x01986634ull
#define CP_VA_DRIVE_TYPE       0x015BF484ull
#define CP_VA_CTX_D30           0x01685078ull
#define CP_VA_RAW_POOL_FULL     0x0198AE7Cull
#define CP_VA_G_73              0x0199EF13ull
#define CP_VA_G_F0              0x0199EF90ull
#define CP_VA_CTRL              0x0199176Cull
#define CP_VA_TS_STATE          0x019917A4ull
#define CP_VA_INFLIGHT_CAP      0x01986610ull
/* timeshift session transition stack (v4.2.2 diagnostics): entries {value,param}
 * pushed by session start(1)/stop(2), drained by the tag-0x73A5A7 materializer */
#define CP_VA_SESS_STACK        0x01685700ull
/* capture-pipeline accounting cluster (read-only telemetry, v4.2.1) */
#define CP_VA_MODE_6604         0x01986604ull
#define CP_VA_MODE_6608         0x01986608ull
#define CP_VA_BUDGET_660C       0x0198660Cull
#define CP_VA_CNT_6618          0x01986618ull

/* AP model .bss value offsets (live-verified by the Stage-1 RO probe:
 * 4AB=1 4AC=14 4AD=0 1B3D=0 on the real camera, 2026-11-27) */
#define AP_BSS_TIME_SHIFT       0x08D37250u /* setting_time_shift (0x4AB) */
#define AP_BSS_PROHIBITED       0x08D9BCF0u /* timeshift_prohibited (0x1B3D) */

/* --- Menu option tables --- */
/* Keep the schema-4 values so existing time and frame selections still load. */
enum {
    LIMIT_COUNT_5 = 0,
    LIMIT_COUNT_10 = 1,
    LIMIT_LEGACY_COUNT_15 = 2,
    LIMIT_TIME = 3,
    LIMIT_MODE_COUNT
};

enum {
    PRE_TIME_COUNT   = 6,
    TRIGGER_COUNT    = 3,
    HEADROOM_COUNT   = 4,
    PRE_RANGE_COUNT  = PRE_TIME_COUNT + 2, /* six time limits, 5 and 10 frames */
    PHOTO_KEY_COUNT  = 4,
    MENU_OPT_COUNT   = 5
};

static const char *const kPreTimeChoices[PRE_TIME_COUNT] = {
    "0.1s", "0.2s", "0.3s", "0.5s", "0.8s", "1.0s"
};
static const uint8_t kPreTimeTicks10ms[PRE_TIME_COUNT] = {
    10u, 20u, 30u, 50u, 80u, 100u
};

static const char *const kTriggerChoices[TRIGGER_COUNT] = {
    "Half-Press(S1)", "AF-ON", "S1 + AF-ON"
};
static const uint8_t kTriggerMaskG_F1[TRIGGER_COUNT] = {
    0x11u, 0x21u, 0x41u
};

static const char *const kLimitModeChoices[LIMIT_MODE_COUNT] = {
    [LIMIT_COUNT_5] = "Count(Safe 5f)",
    [LIMIT_COUNT_10] = "Count(10f)",
    [LIMIT_LEGACY_COUNT_15] = "Count(Safe 5f)",
    [LIMIT_TIME] = "Time (ms)"
};

static const char *const kRangeLogNames[PRE_RANGE_COUNT] = {
    "0.1s", "0.2s", "0.3s", "0.5s", "0.8s", "1.0s", "5f", "10f"
};

/* Legacy config.json headroom_idx indices: 0=Safe(6), 1=Balanced(4), 2=Strict(8), 3=Max(2) */
static const char *const kHeadroomChoices[HEADROOM_COUNT] = {
    "Safe (6 slots)", "Balanced (4)", "Strict (8)", "Max (2 slots)"
};
static const uint32_t kHeadroomSlots[HEADROOM_COUNT] = {
    6u, 4u, 8u, 2u
};

/* --- English UI copy ---
 * NOTE: stage4_log.txt and precap_trace.txt remain strictly ASCII English. */
struct precap_i18n {
    const char *module_title;
    const char *module_desc;
    const char *opt_labels[MENU_OPT_COUNT];
    const char *opt_descs[MENU_OPT_COUNT];
    const char *opt_extra[MENU_OPT_COUNT];
    const char *enable_choice_descs[2];
    const char *range_choices[PRE_RANGE_COUNT];
    const char *range_choice_descs[PRE_RANGE_COUNT];
    const char *trigger_choices[TRIGGER_COUNT];
    const char *trigger_choice_descs[TRIGGER_COUNT];
    const char *headroom_choices[HEADROOM_COUNT];
    const char *headroom_choice_descs[HEADROOM_COUNT];
    const char *collect_choice_descs[2];
    /* Live View toast strings */
    const char *toast_safe_stop_dormant;
    const char *toast_safe_stop_active;
    const char *toast_need_cp_base_boot;
    const char *toast_need_cp_base_arm;
    const char *toast_safety_lock_boot;
    const char *toast_safety_lock_arm;
    const char *toast_cp_api_missing;
    const char *toast_boot_residual;
    const char *toast_off_write_err;
    const char *toast_off_stock;
    const char *toast_off_drain;
    const char *toast_off_stuck;
    const char *toast_arm_while_stuck;
    const char *toast_need_eshutter;
    const char *toast_shutter_restore_pending;
    const char *toast_shutter_restore_failed;
    const char *toast_mode_prohibited;
    const char *toast_cp_read_err_fmt;
    const char *toast_busy_fmt;
    const char *toast_hook_fail_fmt;
    const char *toast_write_err_off;
    const char *toast_on;
    const char *toast_range_fmt;
    const char *toast_trig_fmt;
    const char *toast_headroom_fmt;
    const char *toast_collect_init;
    const char *toast_collect_already;
    const char *toast_collect_no_read;
    const char *toast_collect_thread_fail;
    const char *toast_collect_on;
    const char *toast_collect_off;
    const char *toast_collect_off_idle;
    const char *toast_collect_saved;
    const char *toast_collect_abort;
};

static const struct precap_i18n kI18n[2] = {
    [PILOT_UI_LANG_EN] = {
        .module_title = "Pre-Capture",
        .module_desc =
            "Pre-Capture 5.9.0\n"
            "Restores the last On/Off setting when the camera is idle.\n"
            "Assign Pre-Capture in Custom Key/Dial Set. or Fn Menu Settings.\n"
            "Use Camera Set. Memory to register the current state with mode 1, 2 or 3.\n"
            "Disable module here before removal.",
        .opt_labels = {
            "Pre-Capture",
            "Range",
            "Trigger",
            "RAW Reserve",
            "Trace",
        },
        .opt_descs = {
            "Records frames captured before full shutter press. Select Continuous Shooting first.\n"
            "Turns on Electronic Shutter. Selecting Mechanical Shutter stops Pre-Capture.",
            "Sets how long or how many frames before shutter release to keep.\n"
            "The camera also caps the number of frames to fit the current buffer.",
            "Chooses which button starts pre-buffering frames before you press the shutter all the way down.",
            "Sets the minimum pool units reserved for live shooting.\n"
            "Each frame may use several pool units. Reserve and range options depend on the format.",
            "Records read-only CP/AP debug telemetry to precap_trace.txt on SD card.\n"
            "Does not modify camera memory; resets to Off on reboot.",
        },
        .opt_extra = {
            "Select Continuous Shooting before enabling",
            "Changes apply live when Pre-Capture is On",
            "Hold trigger to buffer, full-press shutter to save",
            "Changing the reserve may shorten the pre-capture range",
            "Read-only trace to SD card; turn Off after testing",
        },
        .enable_choice_descs = {
            "Enable Pre-Capture.\n"
            "Switches to Electronic Shutter before arming.\n"
            "Hold trigger to buffer, full-press shutter to save.",
            "Disable Pre-Capture.\n"
            "Stops pre-buffering. Mechanical Shutter returns when shooting and card writing finish.",
        },
        .range_choices = {
            "0.1 sec",
            "0.2 sec",
            "0.3 sec",
            "0.5 sec",
            "0.8 sec",
            "1.0 sec",
            "5 Frames",
            "10 Frames",
        },
        .range_choice_descs = {
            "Keeps frames from the 0.1 seconds before shutter release.\n"
            "Minimal buffer usage for quick reactions.",
            "Keeps frames from the 0.2 seconds before shutter release.\n"
            "Light buffer load for short anticipation.",
            "Keeps frames from the 0.3 seconds before shutter release.\n"
            "Balanced time window for general action.",
            "Keeps frames from the 0.5 seconds before shutter release.\n"
            "Classic half-second window for unpredictable moments.",
            "Keeps frames from the 0.8 seconds before shutter release.\n"
            "Longer window; allow time for SD card write after bursts.",
            "Keeps frames from the 1.0 second before shutter release.\n"
            "Maximum time window; best with JPEG or moderate burst speed.",
            "Keeps up to 5 frames before shutter release.\n"
            "Most reliable choice for RAW + JPEG with ample buffer headroom.",
            "Keeps up to 10 frames before shutter release.\n"
            "Good for sports and wildlife when you need a longer window.",
        },
        .trigger_choices = {
            "Half-Press (S1)",
            "AF-ON Button",
            "S1 or AF-ON",
        },
        .trigger_choice_descs = {
            "Starts buffering while the shutter button is half-pressed.\n"
            "Best for standard shutter-button focus.",
            "Starts buffering while holding the AF-ON button.\n"
            "Ideal for back-button autofocus workflows.",
            "Starts buffering on either shutter half-press or AF-ON.\n"
            "Convenient when switching between both focus styles.",
        },
        .headroom_choices = {
            "Strict (8)",
            "Safe (6, Rec.)",
            "Balanced (4)",
            "Max (2 Slots)",
        },
        .headroom_choice_descs = {
            "Reserves at least 8 pool units for live shooting.",
            "Reserves at least 6 pool units for live shooting (default).",
            "Reserves at least 4 pool units for live shooting.",
            "Requests 2 pool units. Extra space is reserved for frames in flight.\n"
            "Unavailable when one frame needs more than 2 pool units.",
        },
        .collect_choice_descs = {
            "Start read-only debug telemetry.\n"
            "Samples pipeline, RAW pool, and playback gates to precap_trace.txt without writing CP/AP memory.",
            "Stop debug telemetry and flush the session summary to precap_trace.txt on SD card.",
        },
        .toast_safe_stop_dormant   = "PreCap: SAFE_STOP (dormant)",
        .toast_safe_stop_active    = "PreCap: SAFE_STOP active",
        .toast_need_cp_base_boot   = "PreCap: Need CP Base!",
        .toast_need_cp_base_arm    = "PreCap: Need CP UIPC v4 Base!",
        .toast_safety_lock_boot    = "PreCap locked",
        .toast_safety_lock_arm     = "PreCap locked",
        .toast_cp_api_missing      = "PreCap: CP patch API missing",
        .toast_boot_residual       = "PreCap locked: residual CP settings",
        .toast_off_write_err       = "Stop failed",
        .toast_off_stock           = "PreCap OFF",
        .toast_off_drain           = "Stopping PreCap",
        .toast_off_stuck           = "PreCap OFF - view on card, or reboot",
        .toast_arm_while_stuck     = "PreCap ON - last shots: card or reboot",
        .toast_need_eshutter       = "PreCap: Electronic shutter unavailable",
        .toast_shutter_restore_pending = "Shutter pending",
        .toast_shutter_restore_failed  = "Check shutter type",
        .toast_mode_prohibited     = "PreCap blocked: mode prohibited (E-shutter only)",
        .toast_cp_read_err_fmt     = "PreCap: CP read err (%d/%d)",
        .toast_busy_fmt            = "PreCap: Busy (q=%u ref=%u), wait!",
        .toast_hook_fail_fmt       = "PreCap: %s",
        .toast_write_err_off       = "PreCap: WRITE ERR -> OFF",
        .toast_on                  = "PreCap ON",
        .toast_range_fmt           = "Range: %s",
        .toast_trig_fmt            = "Trigger: %s",
        .toast_headroom_fmt        = "RAW: %s",
        .toast_collect_init        = "Collect: Still initializing...",
        .toast_collect_already     = "Collect: Already ON",
        .toast_collect_no_read     = "Collect: CP read unavailable",
        .toast_collect_thread_fail = "Collect: Failed to start thread",
        .toast_collect_on          = "Trace ON",
        .toast_collect_off         = "Saving trace",
        .toast_collect_off_idle    = "Trace OFF",
        .toast_collect_saved       = "Trace saved",
        .toast_collect_abort       = "Trace failed",
    },

    [PILOT_UI_LANG_ZH] = {
        .module_title = "预拍摄",
        .module_desc =
            "预拍摄 v5.9.0\n"
            "普通档开机后在相机空闲时恢复上次开关。\n"
            "在相机的自定义键或 Fn 菜单设置中分配预拍摄。\n"
            "用「拍摄设置存储」将当前预拍开关登记到机身 1–3 档。\n"
            "移除前请从此处停用模块。",
        .opt_labels = {
            "预拍摄",
            "预拍范围",
            "触发方式",
            "RAW 缓存预留",
            "调试采集",
        },
        .opt_descs = {
            "在完全按下快门前持续预缓存画面，全按时一并保存。\n"
            "请先选择连拍。开启时自动切到电子快门，手动切到机械快门会关闭预拍摄。",
            "设置保存快门前的预拍时长或预拍张数。\n"
            "按时长预拍时，实际保留张数还受当前缓存容量限制。",
            "选择按下哪个按键时开始预缓存快门前的画面，之后完全按下快门即可保存。",
            "设置为实时连拍预留的最少缓存槽位。\n"
            "一张照片可占多个槽位。可选的预留量与预拍范围随画质变化。",
            "以只读方式持续采集 CP/AP 调试状态并保存到存储卡 precap_trace.txt。\n"
            "不修改相机内存；每次开机自动重置为关。",
        },
        .opt_extra = {
            "请先将拍摄模式设为连拍",
            "预拍摄开启时，更改此项会立即生效",
            "按住触发键开始预缓存，全按快门保存画面",
            "更改预留量可能缩短预拍范围",
            "只读记录调试日志，测试完成后建议关闭",
        },
        .enable_choice_descs = {
            "开启预拍摄。\n"
            "拍摄管线空闲时自动切到电子快门。\n"
            "按住触发键开始预缓存，全按快门即保存快门前瞬间。",
            "关闭预拍摄。\n"
            "立即停止预缓存，拍摄和写卡完成后自动恢复机械快门。",
        },
        .range_choices = {
            "0.1 秒",
            "0.2 秒",
            "0.3 秒",
            "0.5 秒",
            "0.8 秒",
            "1.0 秒",
            "5 张",
            "10 张",
        },
        .range_choice_descs = {
            "保留快门前 0.1 秒内的画面。\n"
            "缓存占用极低，适合快速反应抓拍。",
            "保留快门前 0.2 秒内的画面。\n"
            "缓存占用较低，适合短时提前预判。",
            "保留快门前 0.3 秒内的画面。\n"
            "时间窗口与缓存压力较均衡，适合常规动态抓拍。",
            "保留快门前 0.5 秒内的画面。\n"
            "经典半秒预拍窗口，适合捕捉突发瞬间。",
            "保留快门前 0.8 秒内的画面。\n"
            "预拍时间较长，连拍后请等待存储卡写完缓存。",
            "保留快门前 1.0 秒内的画面。\n"
            "最长预拍窗口，建议搭配 JPEG 或中低速连拍使用。",
            "保留全按快门前最多 5 张画面。\n"
            "兼顾抓拍容错与 RAW 缓存余量，日常使用最推荐。",
            "保留全按快门前最多 10 张画面。\n"
            "适合运动、鸟类等需要更长回溯窗口的题材。",
        },
        .trigger_choices = {
            "半按快门",
            "AF-ON 键",
            "半按 / AF-ON",
        },
        .trigger_choice_descs = {
            "半按快门对焦时即开始预缓存。\n"
            "最贴合常规快门键对焦习惯。",
            "按住机背 AF-ON 键时开始预缓存。\n"
            "专为后键对焦习惯设计，互不干扰。",
            "半按快门或按住 AF-ON 键均可开始预缓存。\n"
            "适合两种对焦方式交替使用的场景。",
        },
        .headroom_choices = {
            "保守 (8 槽)",
            "安全 (6 槽/推荐)",
            "均衡 (4 槽)",
            "激进 (2 槽)",
        },
        .headroom_choice_descs = {
            "为实时连拍至少预留 8 个缓存槽位。",
            "为实时连拍至少预留 6 个缓存槽位（默认）。",
            "为实时连拍至少预留 4 个缓存槽位。",
            "目标预留 2 个槽位，另外为在途帧留空间。\n"
            "单张照片需超过 2 个槽位时禁用。",
        },
        .collect_choice_descs = {
            "开启只读调试采集。\n"
            "持续记录管线、RAW 缓存与回放门控状态到 precap_trace.txt，绝不写入相机内存。",
            "停止调试采集，并将本次汇总结果刷新保存到存储卡 precap_trace.txt。",
        },
    },
};

struct stage4_config {
    int32_t pre_time_idx;   /* default 3 = 0.5s */
    int32_t trigger_idx;    /* default 0 = S1 */
    int32_t limit_mode_idx; /* default 0 = Count(Safe 5f) */
    int32_t headroom_idx;   /* default 0 = Safe (6 slots) */
    int32_t photo_key_idx;  /* 0=off, 1=C1, 2=C2, 3=C3 */
    uint32_t memory_saved;
    uint32_t memory_armed;
    uint32_t fn_slots;
    int normal_armed;
};

static int32_t range_idx_from_cfg(const struct stage4_config *c)
{
    if (!c)
        return PRE_TIME_COUNT; /* default 5 Frames = index 6 */
    if (c->limit_mode_idx >= LIMIT_COUNT_5 && c->limit_mode_idx <= LIMIT_COUNT_10)
        return PRE_TIME_COUNT + c->limit_mode_idx;
    if (c->limit_mode_idx == LIMIT_TIME &&
        c->pre_time_idx >= 0 && c->pre_time_idx < PRE_TIME_COUNT)
        return c->pre_time_idx;
    return PRE_TIME_COUNT;
}

static void apply_range_idx_to_cfg(int32_t range_idx, struct stage4_config *c)
{
    if (!c || range_idx < 0 || range_idx >= PRE_RANGE_COUNT)
        return;
    if (range_idx < PRE_TIME_COUNT) {
        c->limit_mode_idx = LIMIT_TIME;
        c->pre_time_idx = range_idx;
    } else {
        c->limit_mode_idx = range_idx - PRE_TIME_COUNT;
    }
}

/* Present headroom options monotonically from Strict(8)->Safe(6)->Balanced(4)->Max(2)
 * while keeping legacy config.json indices (0=6, 1=4, 2=8, 3=2) intact. */
static int32_t headroom_menu_idx_from_cfg(int32_t cfg_idx)
{
    switch (cfg_idx) {
    case 2: return 0; /* Strict (8) */
    case 0: return 1; /* Safe (6, Rec.) */
    case 1: return 2; /* Balanced (4) */
    case 3: return 3; /* Max (2 Slots) */
    default: return 1;
    }
}

static int32_t headroom_cfg_idx_from_menu(int32_t menu_idx)
{
    switch (menu_idx) {
    case 0: return 2; /* Strict (8) */
    case 1: return 0; /* Safe (6, Rec.) */
    case 2: return 1; /* Balanced (4) */
    case 3: return 3; /* Max (2 Slots) */
    default: return 0;
    }
}

/* --- Module state (guarded by g_state_lock) --- */
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
/* v4.2.1: serializes ALL CP memory access (UIPC read/write/patch) inside this
 * module so the always-on recon monitor, the Collect-Mode sampler and menu
 * actions can never interleave transactions on the same channel. Recursive:
 * top-level entry points hold it across whole read->write->verify sequences
 * while helpers (collect_sample / inspect_hook_sites) also lock.
 * Lock order is always g_cp_lock -> g_state_lock, never reversed. */
static pthread_mutex_t g_cp_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
static const PilotApi *g_api = NULL;
static int g_started = 0;
static int g_safe_stop = 0;
static int g_safety_ready = 0;
static int g_safety_locked = 0;
static int g_uipc_v4_ok = 0;
static int g_hooks_installed = 0;
static int g_precap_armed = 0; /* Starts off until a saved body slot is applied. */
static int g_ui_registered = 0;
static uintptr_t g_appfw_base = 0;
static uint32_t g_ap_matched = 0;
static uint32_t g_cp_matched = 0;
static uint32_t g_hook_mask = 0;
static uint32_t g_err_count = 0;
static uint8_t g_last_gf[4] = { 0, 0, 0, 0 };
static int g_precap_gate_lost;          /* guarded by g_state_lock */
static int g_precap_gate_recovered;     /* guarded by g_cp_lock */
static int g_precap_cp_restart_pending; /* guarded by g_cp_lock */
static struct stage4_config g_cfg = { .pre_time_idx = 3 };
static int g_disable_requested;

static void trace_emit(const PilotApi *api, const char *line);
static void resolve_play_field_offsets(const PilotApi *api, uintptr_t base);
static void resolve_memory_dial(const PilotApi *api, uintptr_t base);
static uintptr_t decode_prop_getter(const uint8_t *code, size_t len, uintptr_t pc);

static int shutter_read_enum(const PilotApi *api, uintptr_t base, uintptr_t off);
static int shutter_set_type(const PilotApi *api, uintptr_t base, uint32_t type);
static int shutter_restore_when_idle(const PilotApi *api, uintptr_t base);
static int unhook_cp_ram_to_stock(char *toast_out, size_t toast_cap);

/* The collection toggle is runtime-only and resets on reboot. */
static int g_collect_on = 0;      /* menu toggle value */
static int g_collect_running = 0; /* collector thread active */
static int g_collect_stop_req = 0;

/* Armed-only background RAW-pool baseline reconciler state. */
static int g_reconcile_running = 0;
static int g_photo_key_running;          /* guarded by g_state_lock */
static uint32_t g_reconcile_idle_ticks = 0u; /* guarded by g_cp_lock */
static uint32_t g_reconcile_last_u = 0u;     /* guarded by g_cp_lock */
static int g_raw_freed_ok;                   /* guarded by g_cp_lock; 0x0948 matched CP while idle */
static uint32_t g_raw_freed_last;            /* guarded by g_cp_lock */
static void start_raw_reconcile_worker(void);

static PilotUiOption g_menu_options[MENU_OPT_COUNT];
static PilotUiOptionHelp g_menu_helps[MENU_OPT_COUNT];
static int g_ui_lang = PILOT_UI_LANG_EN;

#ifdef STAGE4_HOST_TEST
extern uintptr_t host_test_find_appfw_base(void);
extern PilotStatus host_test_ui_show_text(const char *text, uint32_t duration_ms);
extern PilotStatus host_test_ui_register_options(const char *module_name,
                                                 PilotUiOption *options,
                                                 size_t option_count);
extern PilotStatus host_test_ui_register_option_help(const char *module_name,
                                                     const PilotUiOptionHelp *helps,
                                                     size_t help_count);
extern PilotStatus host_test_ui_set_module_title(const char *module_name,
                                                 const char *title);
extern PilotStatus host_test_ui_set_module_desc(const char *module_name,
                                                const char *desc);
extern PilotStatus host_test_ui_register_lang_cb(const char *module_name,
                                                 PilotUiLangChangeCb cb,
                                                 void *user);
extern int host_test_ui_get_language(void);
#endif

__attribute__((unused)) static uint64_t rd_u64_le(const uint8_t *b, size_t off)
{
    uint64_t v = 0;
    for (size_t i = 0; i < 8u; ++i)
        v |= (uint64_t)b[off + i] << (8u * i);
    return v;
}

static uint32_t rd_u32_le(const uint8_t *b, size_t off)
{
    return (uint32_t)b[off] |
           ((uint32_t)b[off + 1u] << 8) |
           ((uint32_t)b[off + 2u] << 16) |
           ((uint32_t)b[off + 3u] << 24);
}

static void wr_u32_le(uint8_t *b, size_t off, uint32_t v)
{
    b[off]      = (uint8_t)(v & 0xFFu);
    b[off + 1u] = (uint8_t)((v >> 8) & 0xFFu);
    b[off + 2u] = (uint8_t)((v >> 16) & 0xFFu);
    b[off + 3u] = (uint8_t)((v >> 24) & 0xFFu);
}

static int is_all_zero(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] != 0u)
            return 0;
    }
    return 1;
}

enum cp_state_kind {
    CP_STATE_UNAVAILABLE,
    CP_STATE_EMPTY,
    CP_STATE_STAGE4,
    CP_STATE_FOREIGN,
};

static const char *const kCpStateNames[] = {
    [CP_STATE_UNAVAILABLE] = "unavailable",
    [CP_STATE_EMPTY] = "empty",
    [CP_STATE_STAGE4] = "stage4",
    [CP_STATE_FOREIGN] = "foreign",
};

static enum cp_state_kind classify_cp_state(const uint8_t *state)
{
    if (rd_u32_le(state, 0u) == CP_HOOKS_STATE_MAGIC)
        return CP_STATE_STAGE4;
    return is_all_zero(state, CP_STATE_TOTAL_BYTES) ? CP_STATE_EMPTY : CP_STATE_FOREIGN;
}

static void describe_foreign_cp_state(const uint8_t *state, char *out, size_t cap)
{
    size_t first = 0u;
    while (first < CP_STATE_TOTAL_BYTES && state[first] == 0u)
        ++first;
    snprintf(out, cap, "CP state occupied (first_nonzero=0x%03zx header=0x%08x)",
             first, (unsigned)rd_u32_le(state, 0u));
}

static uint32_t count_active_tokens(const uint8_t *state320)
{
    uint32_t cnt = 0;
    for (uint32_t i = 0; i < CP_TOKEN_SLOTS; ++i) {
        if (rd_u32_le(state320, CP_TOKEN_RING_OFFSET + (size_t)i * 8u) != 0u)
            ++cnt;
    }
    return cnt;
}

static void sleep_ms(uint32_t ms)
{
#ifdef STAGE4_HOST_TEST
    extern void host_test_sleep_ms(uint32_t ms);
    host_test_sleep_ms(ms);
#else
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
#endif
}

static void ui_toast(const char *msg, uint32_t ms)
{
    if (!msg || !msg[0])
        return;
#ifdef STAGE4_HOST_TEST
    (void)host_test_ui_show_text(msg, ms);
#else
    (void)pilot_ui_show_text(msg, ms);
#endif
}

static PilotStatus ui_register(const char *name, PilotUiOption *opts, size_t count)
{
#ifdef STAGE4_HOST_TEST
    return host_test_ui_register_options(name, opts, count);
#else
    return pilot_ui_register_options(name, opts, count);
#endif
}

static void ui_register_option_help(const char *name,
                                    const PilotUiOptionHelp *helps,
                                    size_t count)
{
#ifdef STAGE4_HOST_TEST
    (void)host_test_ui_register_option_help(name, helps, count);
#else
    (void)pilot_ui_register_option_help(name, helps, count);
#endif
}

static void ui_set_module_title(const char *name, const char *title)
{
#ifdef STAGE4_HOST_TEST
    (void)host_test_ui_set_module_title(name, title);
#else
    (void)pilot_ui_set_module_title(name, title);
#endif
}

static void ui_set_module_desc(const char *name, const char *desc)
{
#ifdef STAGE4_HOST_TEST
    (void)host_test_ui_set_module_desc(name, desc);
#else
    (void)pilot_ui_set_module_desc(name, desc);
#endif
}

static void ui_register_lang_cb(const char *name, PilotUiLangChangeCb cb, void *user)
{
#ifdef STAGE4_HOST_TEST
    (void)host_test_ui_register_lang_cb(name, cb, user);
#else
    (void)pilot_ui_register_lang_cb(name, cb, user);
#endif
}

static const struct precap_i18n *ui_str(void)
{
    return &kI18n[PILOT_UI_LANG_EN];
}

static int camera_ui_language(void)
{
#ifdef STAGE4_HOST_TEST
    return host_test_ui_get_language();
#else
    return pilot_ui_get_language();
#endif
}

static void apply_ui_language(int lang)
{
    const int norm = lang == PILOT_UI_LANG_ZH ? PILOT_UI_LANG_ZH : PILOT_UI_LANG_EN;
    const struct precap_i18n *t = &kI18n[norm];

    pthread_mutex_lock(&g_state_lock);
    g_ui_lang = norm;
    g_menu_options[0].label = t->opt_labels[0];
    g_menu_options[1].label = t->opt_labels[1];
    g_menu_options[1].choices = t->range_choices;
    g_menu_options[1].choice_count = PRE_RANGE_COUNT;
    g_menu_options[2].label = t->opt_labels[2];
    g_menu_options[2].choices = t->trigger_choices;
    g_menu_options[2].choice_count = TRIGGER_COUNT;
    g_menu_options[3].label = t->opt_labels[3];
    g_menu_options[3].choices = t->headroom_choices;
    g_menu_options[3].choice_count = HEADROOM_COUNT;
    g_menu_options[4].label = t->opt_labels[4];

    g_menu_helps[0].desc = t->opt_descs[0];
    g_menu_helps[0].choice_descs = t->enable_choice_descs;
    g_menu_helps[0].choice_desc_count = 2u;
    g_menu_helps[0].extra_hint = t->opt_extra[0];

    g_menu_helps[1].desc = t->opt_descs[1];
    g_menu_helps[1].choice_descs = t->range_choice_descs;
    g_menu_helps[1].choice_desc_count = PRE_RANGE_COUNT;
    g_menu_helps[1].extra_hint = t->opt_extra[1];

    g_menu_helps[2].desc = t->opt_descs[2];
    g_menu_helps[2].choice_descs = t->trigger_choice_descs;
    g_menu_helps[2].choice_desc_count = TRIGGER_COUNT;
    g_menu_helps[2].extra_hint = t->opt_extra[2];

    g_menu_helps[3].desc = t->opt_descs[3];
    g_menu_helps[3].choice_descs = t->headroom_choice_descs;
    g_menu_helps[3].choice_desc_count = HEADROOM_COUNT;
    g_menu_helps[3].extra_hint = t->opt_extra[3];

    g_menu_helps[4].desc = t->opt_descs[4];
    g_menu_helps[4].choice_descs = t->collect_choice_descs;
    g_menu_helps[4].choice_desc_count = 2u;
    g_menu_helps[4].extra_hint = t->opt_extra[4];
    pthread_mutex_unlock(&g_state_lock);

    ui_set_module_title(MODULE_UI_NAME, t->module_title);
    ui_set_module_desc(MODULE_UI_NAME, t->module_desc);
    ui_register_option_help(MODULE_UI_NAME, g_menu_helps, MENU_OPT_COUNT);
}

static void on_ui_lang_change(int lang, void *user)
{
    (void)user;
    apply_ui_language(lang);
}

/* Archive before truncating. If a file cannot be read or copied, keep the
 * original and leave the other sinks available. Use the binary API when
 * present so traces produced by older versions are copied byte for byte. */
static int open_log_file(const PilotApi *api, const char *name, const char *previous,
                         const char *header)
{
    const PilotFileApi *file = api ? api->file : NULL;
    if (!file || file->struct_size < offsetof(PilotFileApi, read_bytes) ||
        !file->write || !file->append || (previous && !file->read))
        return 0;
    if (previous) {
        const size_t cap = LOG_ARCHIVE_CAP + 2u;
        char *copy = calloc(cap, 1u);
        if (!copy)
            return 0;
        const int binary = file->struct_size >= sizeof(*file) && file->read_bytes && file->write_bytes;
        size_t len = 0;
        PilotStatus rc;
        if (binary) {
            rc = file->read_bytes(file, name, copy, cap, &len);
        } else {
            rc = file->read(file, name, copy, cap);
            len = strnlen(copy, cap);
        }
        int archived = rc == PILOT_STATUS_NOT_FOUND;
        if (rc == PILOT_STATUS_OK && len <= LOG_ARCHIVE_CAP)
            archived = len == 0u || (binary ? file->write_bytes(file, previous, copy, len)
                                             : file->write(file, previous, copy)) == PILOT_STATUS_OK;
        free(copy);
        if (!archived)
            return 0;
    }
    return file->write(file, name, header) == PILOT_STATUS_OK;
}

/* One banner per boot, so a trace sent without context still says which build
 * wrote it, whether the safety gates passed, and what the operator's settings
 * were. Written after the self-test, before anything else can append. */
static void trace_boot_banner(const PilotApi *api)
{
    if (!api)
        return;
    char utc[40];
    utc[0] = '\0';
    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    char line[640];
    int armed = 0, ready = 0, locked = 0, uipc = 0, safe = 0, hooks = 0;
    uintptr_t base = 0u;
    uint32_t hmask = 0u;
    struct stage4_config cfg;
    pthread_mutex_lock(&g_state_lock);
    armed = g_precap_armed;
    ready = g_safety_ready;
    locked = g_safety_locked;
    uipc = g_uipc_v4_ok;
    safe = g_safe_stop;
    hooks = g_hooks_installed;
    hmask = g_hook_mask;
    base = g_appfw_base;
    cfg = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    snprintf(line, sizeof(line),
             "=== A6700 PreCap boot utc=%s module=%s appfw=0x%llx ===",
             utc[0] ? utc : "no-utc", STAGE4_VERSION, (unsigned long long)base);
    trace_emit(api, line);

    snprintf(line, sizeof(line),
             "[BOOT_ENV] ready=%d locked=%d uipc=%d safe_stop=%d armed=%d "
             "hooks=%d mask=0x%x ap_patch=%d",
             ready, locked, uipc, safe, armed, hooks, (unsigned)hmask,
             (api->memory_patch != NULL) ? 1 : 0);
    trace_emit(api, line);

    snprintf(line, sizeof(line),
             "[BOOT_CFG] mode=%s time=%s trig=%s headroom=%u",
             kLimitModeChoices[cfg.limit_mode_idx],
             kPreTimeChoices[cfg.pre_time_idx],
             kTriggerChoices[cfg.trigger_idx],
             kHeadroomSlots[cfg.headroom_idx]);
    trace_emit(api, line);

    snprintf(line, sizeof(line),
             "[BOOT_MAP] shutter_set=0x%llx reg_set=0x%llx reg_act=0x%llx "
             "inh=0x%llx 1b3d=0x%llx wbuf1=0x%llx wbuf2=0x%llx lang=0x%llx",
             (unsigned long long)g_shutter_set_off,
             (unsigned long long)g_reg_set_off,
             (unsigned long long)g_reg_act_off,
             (unsigned long long)g_play_gate_off[GATE_INH_START_PLAY],
             (unsigned long long)AP_BSS_PROHIBITED,
             (unsigned long long)g_wbuf_s1_off,
             (unsigned long long)g_wbuf_s2_off,
             (unsigned long long)g_lang_off);
    trace_emit(api, line);

    /* Shutter bookkeeping, so an unexpected e-shutter after a reboot is
     * explainable from the file alone. */
    uint8_t sh[4] = { 0 };
    const char *shname = "unread";
    if (api->memory_read && base != 0u &&
        api->memory_read(base + g_shutter_set_off, sh, sizeof(sh)) == PILOT_STATUS_OK)
        shname = (rd_u32_le(sh, 0u) == SHUTTER_ELECTRONIC) ? "electronic" : "mechanical";
    snprintf(line, sizeof(line), "[BOOT_SHUTTER] now=%s", shname);
    trace_emit(api, line);
}

static pthread_mutex_t g_event_log_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_log_lines;
static unsigned g_log_file_lines;
static int g_log_file_available;

/* Caller holds g_event_log_lock. */
static int open_event_log(const PilotApi *api, const char *label)
{
    char header[160];
    snprintf(header, sizeof(header), "=== A6700 Pre-Capture Stage-4 Log (%s; %s) ===\n",
             STAGE4_VERSION, label);
    g_log_file_lines = 0;
    return open_log_file(api, LOG_FILE_NAME, LOG_PREVIOUS_NAME, header);
}

static void start_event_log(const PilotApi *api)
{
    pthread_mutex_lock(&g_event_log_lock);
    g_log_lines = 0;
    g_log_file_available = open_event_log(api, "startup");
    const int opened = g_log_file_available;
    pthread_mutex_unlock(&g_event_log_lock);
    if (!opened && api->log && api->log->print)
        (void)api->log->print("PRECAP_EVENT_LOG_UNAVAILABLE: prior log preserved when archive cannot be written");
}

static void log_event(const char *level, const char *tag, const char *detail)
{
    const PilotApi *api;
    char utc[40];
    char line[384];
    char with_nl[400];

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    pthread_mutex_unlock(&g_state_lock);
    if (!api)
        return;

    utc[0] = '\0';
    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    pthread_mutex_lock(&g_event_log_lock);
    snprintf(line, sizeof(line), "[%s][%s][#%u] %s: %s",
             utc[0] ? utc : "no-utc",
             level ? level : "INFO",
             (unsigned)++g_log_lines,
             tag ? tag : "EVENT",
             detail ? detail : "");

    const int was_available = g_log_file_available;
    if (g_log_file_available && g_log_file_lines == MAX_LOG_LINES)
        g_log_file_available = open_event_log(api, "continued");
    if (g_log_file_available) {
        snprintf(with_nl, sizeof(with_nl), "%s\n", line);
        if (api->file->append(api->file, LOG_FILE_NAME, with_nl) == PILOT_STATUS_OK)
            ++g_log_file_lines;
        else
            g_log_file_available = 0;
    }
    const int failed = was_available && !g_log_file_available;
    pthread_mutex_unlock(&g_event_log_lock);

    if (api->mlog && api->mlog->print)
        (void)api->mlog->print(api->mlog, line);
    if (failed && api->log && api->log->print)
        (void)api->log->print("PRECAP_EVENT_LOG_UNAVAILABLE: event file stopped after an I/O failure");

    /* Mirror the records that matter into the trace, so one file is enough to
     * explain a session: failures must never live only in the other log. */
    if (level && (strcmp(level, "WARN") == 0 || strcmp(level, "ERROR") == 0))
        trace_emit(api, line);
}

/* Append to a growing telemetry line without ever leaving `*used` outside the
 * buffer. Keeping `*used` clamped also keeps `buf + *used` a valid pointer for
 * the next call, which a bare `snprintf` return value does not guarantee: it
 * reports the length it *would* have written. */
static void line_append(char *buf, size_t cap, size_t *used, const char *fmt, ...)
{
    if (cap == 0u)
        return;
    if (*used >= cap)
        *used = cap - 1u;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        buf[*used] = '\0';
        return;
    }
    *used += (size_t)n;
    if (*used >= cap) {
        *used = cap - 1u;
        buf[*used] = '\0';
    }
}

/* Serializes precap_trace.txt appends: the Collect-Mode worker and the menu
 * threads (Fix PLAY Block, its re-check) can all append now, and the Pilot file
 * API gives no interleaving guarantee for concurrent appends. */
static pthread_mutex_t g_trace_lock = PTHREAD_MUTEX_INITIALIZER;

/* Trace bookkeeping, all under g_trace_lock. Kept small and explicit so a
 * returned file can be reasoned about without guessing how it was written. */
static uint32_t g_trace_seq;        /* records actually appended */
static uint32_t g_trace_bytes;
static uint32_t g_trace_dup_hash;   /* hash of the last payload written */
static size_t g_trace_dup_len;
static uint32_t g_trace_dup_count;
static int g_trace_capped;          /* byte budget reached; stops appending */
static int g_trace_file_available;
static int g_trace_had_collect;

static int start_trace_file(const PilotApi *api, const char *header, int collect)
{
    pthread_mutex_lock(&g_trace_lock);
    const char *prev = !collect || g_trace_had_collect || !g_trace_file_available
        ? TRACE_PREVIOUS_NAME : NULL;
    const int opened = open_log_file(api, TRACE_FILE_NAME, prev, header);
    g_trace_file_available = opened;
    if (opened) {
        g_trace_had_collect = collect;
        g_trace_bytes = (uint32_t)strlen(header);
        g_trace_seq = 0;
        g_trace_dup_count = 0;
        g_trace_capped = 0;
    }
    pthread_mutex_unlock(&g_trace_lock);
    return opened;
}

static uint32_t trace_hash(const char *s, size_t len)
{
    uint32_t h = 2166136261u;       /* FNV-1a */
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

static void trace_append_locked(const PilotApi *api, const char *line, size_t len)
{
    char with_nl[642];
    if (!g_trace_file_available || g_trace_capped)
        return;
    if (len > sizeof(with_nl) - 2u)
        len = sizeof(with_nl) - 2u;
    if (g_trace_bytes + len + 1u > TRACE_BYTE_CAP) {
        /* Announce the truncation once, then stay quiet: a file that silently
         * stops growing is impossible to tell apart from "nothing happened". */
        static const char kCap[] = "[LOG_CAP] trace byte budget reached; no further records\n";
        g_trace_capped = 1;
        if (api->file && api->file->append)
            (void)api->file->append(api->file, TRACE_FILE_NAME, kCap);
        return;
    }
    memcpy(with_nl, line, len);
    with_nl[len] = '\n';
    /* The Pilot file API takes a C string, so the buffer must be terminated:
     * without this the append writes past the newline and spills whatever was
     * on the stack, which is what put binary noise into the trace on device. */
    with_nl[len + 1u] = '\0';
    if (api->file && api->file->append) {
        if (api->file->append(api->file, TRACE_FILE_NAME, with_nl) == PILOT_STATUS_OK) {
            g_trace_bytes += (uint32_t)len + 1u;
            ++g_trace_seq;
        }
    }
}

/* Collapse a run of identical consecutive records into one plus a repeat count.
 * A stuck value re-emitted every poll would otherwise bury the interesting
 * transitions under hundreds of identical lines. */
static void trace_flush_repeat_locked(const PilotApi *api)
{
    if (g_trace_dup_count > 1u) {
        char rep[96];
        const int n = snprintf(rep, sizeof(rep), "[LOG_REPEAT] previous record repeated %u more times",
                               (unsigned)(g_trace_dup_count - 1u));
        if (n > 0)
            trace_append_locked(api, rep, (size_t)n);
    }
    g_trace_dup_count = 0u;
}

static void trace_emit(const PilotApi *api, const char *line)
{
    if (!api || !line)
        return;
    const size_t len = strlen(line);
    pthread_mutex_lock(&g_trace_lock);
    const uint32_t h = trace_hash(line, len);
    if (g_trace_dup_count != 0u && h == g_trace_dup_hash && len == g_trace_dup_len) {
        ++g_trace_dup_count;
        pthread_mutex_unlock(&g_trace_lock);
        return;
    }
    trace_flush_repeat_locked(api);
    trace_append_locked(api, line, len);
    g_trace_dup_hash = h;
    g_trace_dup_len = len;
    g_trace_dup_count = 1u;
    pthread_mutex_unlock(&g_trace_lock);
}

/* Flush a pending repeat count; called when a session ends so the tail of a
 * file is not left holding an unreported run. */
static void trace_flush_repeat(const PilotApi *api)
{
    if (!api)
        return;
    pthread_mutex_lock(&g_trace_lock);
    trace_flush_repeat_locked(api);
    pthread_mutex_unlock(&g_trace_lock);
}

/* Wall-clock stamp for telemetry lines, so a returned trace can be aligned with
 * what the operator did without arithmetic. api->time_utc yields e.g.
 * "2026-11-27T23:20:00Z"; keep only the time part. */
static void utc_hhmmss(const PilotApi *api, char *out, size_t cap)
{
    char full[40];
    full[0] = '\0';
    if (api && api->time_utc)
        (void)api->time_utc(full, sizeof(full));
    const char *t = full[0] ? full : "";
    const char *tt = strchr(t, 'T');
    if (!tt)
        tt = t;
    else
        ++tt;
    const char *src = tt[0] ? tt : "no-utc";
    snprintf(out, cap, "%.*s", (int)(cap > 0u ? cap - 1u : 0u), src);
}

static void fmt_hex(const uint8_t *buf, size_t len, char *out, size_t cap)
{
    static const char kHex[] = "0123456789abcdef";
    size_t pos = 0;
    for (size_t i = 0; i < len && pos + 2u < cap; ++i) {
        out[pos++] = kHex[(buf[i] >> 4) & 0xFu];
        out[pos++] = kHex[buf[i] & 0xFu];
    }
    if (cap > 0)
        out[pos < cap ? pos : cap - 1u] = '\0';
}

/* --- Config load/save (schema=4, strict bounds, no glibc>=2.26 symbols) --- */
static void cfg_set_defaults(struct stage4_config *c)
{
    c->pre_time_idx = 3;   /* 0.5s */
    c->trigger_idx = 0;    /* Half-Press(S1) */
    c->limit_mode_idx = LIMIT_COUNT_5;
    c->headroom_idx = 0;   /* Safe (6 slots) */
    c->photo_key_idx = 0;
    c->memory_saved = 0;
    c->memory_armed = 0;
    c->fn_slots = 0;
    c->normal_armed = 0;
}

static int parse_json_int_key(const char *json, const char *key, int32_t *out)
{
    const char *p = strstr(json, key);
    int neg = 0;
    int64_t val = 0;
    int digits = 0;
    if (!p)
        return 0;
    p += strlen(key);
    p += strspn(p, " \t\r\n");
    if (*p++ != ':')
        return 0;
    p += strspn(p, " \t\r\n");
    if (*p == '-') {
        neg = 1;
        ++p;
    } else if (*p == '+') {
        ++p;
    }
    while (*p >= '0' && *p <= '9') {
        if (digits < 10)
            val = val * 10 + (int64_t)(*p - '0');
        ++digits;
        ++p;
    }
    p += strspn(p, " \t\r\n");
    if (digits == 0 || digits > 9 || (*p != ',' && *p != '}'))
        return 0;
    *out = (int32_t)(neg ? -val : val);
    return 1;
}

static int cfg_save_locked(const PilotApi *api, const struct stage4_config *c)
{
    char buf[320];
    if (!api || !api->file || !api->file->write)
        return 0;
    snprintf(buf, sizeof(buf),
             "{\n"
             "  \"schema\": 4,\n"
             "  \"pre_time_idx\": %d,\n"
             "  \"trigger_idx\": %d,\n"
             "  \"limit_mode_idx\": %d,\n"
             "  \"headroom_idx\": %d,\n"
             "  \"photo_key_idx\": %d,\n"
             "  \"memory_saved\": %u,\n"
             "  \"memory_armed\": %u,\n"
             "  \"fn_slots\": %u,\n"
             "  \"normal_armed\": %d\n"
             "}\n",
             (int)c->pre_time_idx,
             (int)c->trigger_idx,
             (int)c->limit_mode_idx,
             (int)c->headroom_idx, (int)c->photo_key_idx,
             (unsigned)c->memory_saved, (unsigned)c->memory_armed,
             (unsigned)c->fn_slots, c->normal_armed);
    if (api->file->write(api->file, CONFIG_FILE_NAME, buf) == PILOT_STATUS_OK)
        return 1;
    ++g_err_count;
    return 0;
}

/* The permission to arm at boot must be the final field in a complete file.
 * Older files, torn writes, and other values all leave the camera disarmed. */
static int cfg_saved_normal_armed(const char *buf)
{
    static const char key[] = "\"normal_armed\"";
    static const char whitespace[] = " \t\r\n";
    const char *p = strstr(buf, key);
    if (!p)
        return 0;
    p += sizeof(key) - 1u;
    p += strspn(p, whitespace);
    if (*p++ != ':')
        return 0;
    p += strspn(p, whitespace);
    if (*p++ != '1')
        return 0;
    p += strspn(p, whitespace);
    return *p == '}' && p[1 + strspn(p + 1, whitespace)] == '\0';
}

static void cfg_load_or_default(const PilotApi *api)
{
    char buf[512];
    struct stage4_config loaded;
    int32_t schema = 0;
    int ok = 0;
    PilotStatus read_status = PILOT_STATUS_UNSUPPORTED;

    cfg_set_defaults(&loaded);
    if (api && api->file && api->file->read) {
        memset(buf, 0, sizeof(buf));
        read_status = api->file->read(api->file, CONFIG_FILE_NAME, buf, sizeof(buf) - 1u);
        const char *start = buf + strspn(buf, " \t\r\n");
        size_t end = strlen(start);
        while (end > 0 && strchr(" \t\r\n", start[end - 1u]))
            --end;
        if (read_status == PILOT_STATUS_OK && end > 1u && start[0] == '{' && start[end - 1u] == '}') {
            int32_t t = -1, tr = -1, lm = -1, hr = -1;
            if (parse_json_int_key(buf, "\"schema\"", &schema) &&
                schema == 4 &&
                parse_json_int_key(buf, "\"pre_time_idx\"", &t) &&
                parse_json_int_key(buf, "\"trigger_idx\"", &tr) &&
                parse_json_int_key(buf, "\"limit_mode_idx\"", &lm) &&
                parse_json_int_key(buf, "\"headroom_idx\"", &hr) &&
                t >= 0 && t < PRE_TIME_COUNT &&
                tr >= 0 && tr < TRIGGER_COUNT &&
                lm >= 0 && lm < LIMIT_MODE_COUNT &&
                hr >= 0 && hr < HEADROOM_COUNT) {
                loaded.pre_time_idx = t;
                loaded.trigger_idx = tr;
                loaded.limit_mode_idx = lm == LIMIT_LEGACY_COUNT_15 ? LIMIT_COUNT_5 : lm;
                loaded.headroom_idx = hr;
                int32_t key;
                if (parse_json_int_key(buf, "\"photo_key_idx\"", &key) &&
                    key >= 0 && key < PHOTO_KEY_COUNT)
                    loaded.photo_key_idx = key;
                int32_t saved, armed;
                if (parse_json_int_key(buf, "\"memory_saved\"", &saved) &&
                    parse_json_int_key(buf, "\"memory_armed\"", &armed) &&
                    saved >= 0 && saved < 8 && armed >= 0 && (armed & ~saved) == 0) {
                    loaded.memory_saved = (uint32_t)saved;
                    loaded.memory_armed = (uint32_t)armed;
                }
                int32_t fn_slots;
                if (parse_json_int_key(buf, "\"fn_slots\"", &fn_slots) &&
                    fn_slots >= 0 && fn_slots < (1 << PILOT_UI_NATIVE_FN_COUNT))
                    loaded.fn_slots = (uint32_t)fn_slots;
                loaded.normal_armed = cfg_saved_normal_armed(buf);
                ok = 1;
            }
        }
    }

    pthread_mutex_lock(&g_state_lock);
    g_cfg = loaded;
    if (read_status == PILOT_STATUS_NOT_FOUND)
        cfg_save_locked(api, &g_cfg);
    pthread_mutex_unlock(&g_state_lock);

    if (ok) {
        char msg[192];
        snprintf(msg, sizeof(msg), "loaded time=%s trig=%s mode=%s headroom=%s (boot armed=OFF)",
                 kPreTimeChoices[loaded.pre_time_idx],
                 kTriggerChoices[loaded.trigger_idx],
                 kLimitModeChoices[loaded.limit_mode_idx],
                 kHeadroomChoices[loaded.headroom_idx]);
        log_event("INFO", "CFG_LOADED", msg);
    } else {
        log_event("WARN", "CFG_FALLBACK_DEFAULT", read_status == PILOT_STATUS_NOT_FOUND
                  ? "new config defaults; boot armed=OFF"
                  : "config unreadable or incomplete; using disarmed defaults in RAM");
    }
}

/* --- appFw.so base lookup --- */
#ifndef STAGE4_HOST_TEST
static int appfw_phdr_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    uintptr_t *base_out = (uintptr_t *)data;
    if (info->dlpi_name && strstr(info->dlpi_name, "appFw.so")) {
        *base_out = (uintptr_t)info->dlpi_addr;
        return 1;
    }
    return 0;
}
#endif

static uintptr_t find_appfw_base(void)
{
#ifdef STAGE4_HOST_TEST
    return host_test_find_appfw_base();
#else
    uintptr_t base = 0;
    (void)dl_iterate_phdr(appfw_phdr_cb, &base);
    return base;
#endif
}

/* --- Build desired 4-byte G+0xF0..0xF3 payload --- */
static void compute_target_gf(int arm, const struct stage4_config *c, uint8_t out[4])
{
    if (!arm || !c) {
        out[0] = 0x00u;
        out[1] = 0x00u;
        out[2] = 0x00u;
        out[3] = 0x00u;
        return;
    }
    out[0] = 0x10u; /* bit4 enables fn_b1b378 -> kind=2 */
    out[1] = kTriggerMaskG_F1[c->trigger_idx];
    if (c->limit_mode_idx == LIMIT_TIME) {
        out[2] = 0x01u;
        out[3] = kPreTimeTicks10ms[c->pre_time_idx];
    } else {
        out[2] = 0x00u;
        out[3] = c->limit_mode_idx == LIMIT_COUNT_10 ? 10u : 5u;
    }
}

/* --- Helper: inspect 3 CP hook sites (returns bitmask 0..7, or -1 on unexpected/IO) --- */
/* --- 0x1007 gate bypass (pre-capture only) --------------------------------
 *
 * The capture-completion function 0x46B24C is the only place that emits the
 * 0x1007 "count completed" notification. It has two suppressors:
 *
 *   0x46B2F2  cmp.w sb, #0        sb = *(0x01986610)
 *   0x46B2F6  beq   -> 0x46B35E   send internal 0x1000 only, skip everything
 *   0x46B30A  cmp.w sl, #0        sl = *(capture_ctx + 8), a mode enum
 *   0x46B30E  bne   -> 0x46B366   skip the whole 0x1007 block
 *
 * On device the counter stays at 1, so the first suppressor should not fire;
 * the mode field is the remaining suspect. Bypassing the second branch lets CP
 * emit 0x1007 with the TRUE count (the payload is sb itself, msg[0xc]), which is
 * exactly the notification AP needs in order to finish content registration.
 *
 * This is deliberately a 2-byte, always-reversible patch applied ONLY while
 * pre-capture is armed: the gate presumably protects non-still recording modes,
 * so it must be back in place the moment we are not doing pre-capture.
 */
/* --- read-only model-table probe -----------------------------------------
 *
 * The slot 0x08D2D3A4 is only a published cache: the authoritative value of
 * 0x011C lives in the model hash map at 0x8D22F98, and the mover 0x2FB6D04
 * copies it from there (0x2FC1CC8 ldr w21,[x0] on the pointer returned by the
 * lookup at 0x2FB6C0C, which is payload+0xC).
 *
 * So the decisive question -- "did the completion write the map, or did the
 * publish step never run?" -- can be answered by reading the map entry. Layout:
 *
 *   map + 0x00 : bucket array pointer (8 bytes per entry)
 *   map + 0x08 : bucket count
 *   buckets[b] : node*
 *   node + 0x00: payload*
 *   payload + 0x00: next*
 *   payload + 0x08: key   (property id)
 *   payload + 0x0C: value (authoritative)
 *
 * Strictly read only, with a hop limit so a corrupt chain cannot spin.
 */
#define AP_VA_MODEL_MAP 0x138BDA18u   /* source table; 0x8D22F98 is the SLOT base */

#define CP_VA_1007_GATE  0x0046B2F6ull   /* count==0 suppressor in 0x46B24C */
static const uint8_t kGateStock[2] = { 0x32u, 0xD0u }; /* beq 0x46B35E */
static const uint8_t kGateBypass[2] = { 0x00u, 0xBFu }; /* nop */

static int gate_bypass_restore(const PilotApi *api, char *out, size_t cap)
{
    uint8_t cur[2] = { 0 };
    if (api->cp_mem->read(CP_VA_1007_GATE, cur, sizeof(cur)) != PILOT_STATUS_OK) {
        snprintf(out, cap, "gate unreadable on restore");
        return 0;
    }
    if (memcmp(cur, kGateStock, sizeof(cur)) == 0) {
        snprintf(out, cap, "gate already stock");
        return 1;
    }
    if (memcmp(cur, kGateBypass, sizeof(cur)) != 0) {
        snprintf(out, cap, "gate bytes %02x %02x neither stock nor ours", cur[0], cur[1]);
        return 0;
    }
    if (api->cp_mem->patch(CP_VA_1007_GATE, kGateBypass, kGateStock,
                           sizeof(kGateStock)) != PILOT_STATUS_OK) {
        snprintf(out, cap, "gate restore patch failed");
        return 0;
    }
    uint8_t back[2] = { 0 };
    if (api->cp_mem->read(CP_VA_1007_GATE, back, sizeof(back)) != PILOT_STATUS_OK ||
        memcmp(back, kGateStock, sizeof(back)) != 0) {
        snprintf(out, cap, "gate restore verify failed");
        return 0;
    }
    snprintf(out, cap, "gate restored (nop->beq)");
    return 1;
}


/* --- v5.4.0-fixcount: hold the wrong completion count and publish the real one.
 *
 * CP holds the first 0x1007 notice of a batch (so AP never sees count 0/1), and
 * a second stub publishes the count AP prepared once a UIPC message reaches the
 * receive-loop tail. AP only ever writes the CP data cave: no code segment write
 * happens at runtime, so a late write can never touch stock code. */
#define CP_VA_GATE_SITE     0x0046B2F6ull
#define CP_VA_POST_SKIP     0x0046B300ull  /* bgt that skips the 0x1000 post */
#define CP_VA_TAIL          ((uint64_t)CP_HOOKS_STATE_BASE + 0x140ull)
#define CP_VA_RAW_U_BASE    (CP_VA_TAIL + 4ull) /* 0x01ABD944: AP-reconciled RAW baseline */
#define CP_VA_SWITCH_S1    (CP_VA_TAIL + 8ull)
#define CP_VA_DRIVE_EPOCH  (CP_VA_TAIL + 12ull)
#define CP_VA_DRIVE_ACK    (CP_VA_TAIL + 16ull)
#define CP_VA_ARMED_DRIVE    ((uint64_t)CP_HOOKS_STATE_BASE + 0x1C0ull)
#define CP_VA_HI_DROP_STATS  (CP_VA_ARMED_DRIVE + 4ull)

static void ap_read_wbuf(const PilotApi *api, uintptr_t base,
                         uint32_t *total_out, int *known_out)
{
    uint32_t total = 0u;
    int known = 0;
    if (api && api->memory_read && base != 0u) {
        uint8_t b4[4] = { 0 };
        if (api->memory_read(base + g_wbuf_s1_off, b4, sizeof(b4)) == PILOT_STATUS_OK) {
            int32_t v = (int32_t)rd_u32_le(b4, 0u);
            known = 1;
            if (v > 0)
                total += (uint32_t)v;
        }
        if (api->memory_read(base + g_wbuf_s2_off, b4, sizeof(b4)) == PILOT_STATUS_OK) {
            int32_t v = (int32_t)rd_u32_le(b4, 0u);
            known = 1;
            if (v > 0)
                total += (uint32_t)v;
        }
    }
    if (total_out) *total_out = total;
    if (known_out) *known_out = known;
}

/* Return the drive latch (Hi+=1, Hi=2), zero for other drives,
 * or -1 when the native drive cannot be read. */
static int precap_selected_drive(const PilotApi *api)
{
    uint8_t drive[8];
    if (!api || !api->cp_mem || !api->cp_mem->read ||
        api->cp_mem->read(CP_VA_DRIVE_TYPE, drive, sizeof(drive)) != PILOT_STATUS_OK)
        return -1;
    if (rd_u32_le(drive, 0u) != 1u)
        return 0;
    const uint32_t speed = rd_u32_le(drive, 4u);
    if (speed == 3u)
        return 1;
    return speed == 0u ? 2 : 0;
}

#include "pilot_precapture_capacity.inc"

static int precap_read_armed_drive(const PilotApi *api)
{
    uint8_t word[4];
    if (api->cp_mem->read(CP_VA_ARMED_DRIVE, word, sizeof(word)) != PILOT_STATUS_OK)
        return -1;
    const uint32_t mode = rd_u32_le(word, 0u);
    return mode <= 3u ? (int)mode : -1;
}

static int ap_read_raw_freed(const PilotApi *api, uintptr_t base, uint32_t *freed_out)
{
    uint8_t b4[4];
    if (!api->memory_read || base == 0u ||
        api->memory_read(base + g_raw_freed_off, b4, sizeof(b4)) != PILOT_STATUS_OK)
        return 0;
    *freed_out = rd_u32_le(b4, 0u);
    return 1;
}

/* Returns 1 when AP takes or registers a photo. */
static int ap_is_shooting(const PilotApi *api, uintptr_t base)
{
    const uintptr_t off[] = { g_reg_set_off, g_play_gate_off[GATE_STILL_IMG_SHOOT],
                              g_play_gate_off[GATE_STILL_SHOOT] };
    uint8_t b4[4];
    for (size_t i = 0; i < sizeof(off) / sizeof(off[0]); ++i)
        if (api->memory_read(base + off[i], b4, sizeof(b4)) == PILOT_STATUS_OK &&
            rd_u32_le(b4, 0u) != 0u)
            return 1;
    return 0;
}

/* Returns 1 when all readable AP shooting/registration/SD-write indicators are idle. */
static int ap_check_write_idle(const PilotApi *api, uintptr_t base,
                               uint32_t *wbuf_total_out, int *wbuf_known_out)
{
    uint32_t total = 0u;
    int known = 0;
    int idle = 1;

    ap_read_wbuf(api, base, &total, &known);
    if (total > 0u)
        idle = 0;

    if (api && api->memory_read && base != 0u) {
        uint8_t b4[4] = { 0 };
        if (ap_is_shooting(api, base))
            idle = 0;
        if (api->memory_read(base + g_play_gate_off[GATE_AF_ON], b4, sizeof(b4)) == PILOT_STATUS_OK &&
            rd_u32_le(b4, 0u) != 0u)
            idle = 0;
    }

    if (wbuf_total_out) *wbuf_total_out = total;
    if (wbuf_known_out) *wbuf_known_out = known;
    return idle;
}


static int __attribute__((unused)) patch_checked(const PilotApi *api, uint64_t addr, const uint8_t *stock,
                         const uint8_t *want, size_t len, char *out, size_t cap)
{
    uint8_t cur[4] = { 0 };
    uint8_t back[4] = { 0 };
    if (api->cp_mem->read(addr, cur, len) != PILOT_STATUS_OK) {
        snprintf(out, cap, "site 0x%llx unreadable", (unsigned long long)addr);
        return 0;
    }
    if (memcmp(cur, want, len) == 0)
        return 1;                              /* already installed */
    if (memcmp(cur, stock, len) != 0) {
        snprintf(out, cap, "site 0x%llx foreign %02x%02x%02x%02x",
                 (unsigned long long)addr, cur[0], cur[1], cur[2], cur[3]);
        return 0;
    }
    if (api->cp_mem->patch(addr, stock, want, len) != PILOT_STATUS_OK) {
        snprintf(out, cap, "site 0x%llx patch failed", (unsigned long long)addr);
        return 0;
    }
    if (api->cp_mem->read(addr, back, len) != PILOT_STATUS_OK || memcmp(back, want, len) != 0) {
        snprintf(out, cap, "site 0x%llx verify failed", (unsigned long long)addr);
        return 0;
    }
    return 1;
}

static uint16_t g_first_trace_counter;   /* serialized by g_cp_lock */

static int fix_sites_install(const PilotApi *api, uint32_t init_lamp_cnt,
                             uint32_t init_raw_u_base, char *out, size_t cap)
{
    uint8_t tail[128], check[128];
    memset(tail, 0, sizeof(tail));
    wr_u32_le(tail, 0u, init_lamp_cnt);
    wr_u32_le(tail, 4u, init_raw_u_base);
    if (++g_first_trace_counter == 0u)
        ++g_first_trace_counter;
    wr_u32_le(tail, 0x18u, (uint32_t)g_first_trace_counter << 16);
    if (!api || !api->cp_mem || !api->cp_mem->write) {
        snprintf(out, cap, "cp mem api missing");
        return 0;
    }
    /* Initialize state tail: +0x00 lamp_filtered_cnt, +0x04 raw_u_base. */
    if (api->cp_mem->write(CP_VA_TAIL, tail, sizeof(tail)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_TAIL, check, sizeof(check)) != PILOT_STATUS_OK ||
        memcmp(tail, check, sizeof(tail)) != 0) {
        snprintf(out, cap, "state tail init not confirmed");
        return 0;
    }
    snprintf(out, cap, "state tail init (raw_u_base=%u, stock 0x1007 active)",
             (unsigned)init_raw_u_base);
    return 1;
}

static int fix_sites_restore(const PilotApi *api, char *out, size_t cap)
{
    (void)api;
    snprintf(out, cap, "no extra fix sites active");
    return 1;
}


static int inspect_hook_sites(const PilotApi *api, uint32_t *mask_out)
{
    uint32_t mask = 0;
    for (size_t i = 0; i < CP_HOOK_SITE_COUNT; ++i) {
        uint8_t got[4] = { 0, 0, 0, 0 };
        PilotStatus rc = api->cp_mem->read(kCpHookSites[i].va, got, sizeof(got));
        if (rc != PILOT_STATUS_OK)
            return -1;
        if (memcmp(got, kCpHookSites[i].patch, 4u) == 0) {
            mask |= (1u << i);
        } else if (memcmp(got, kCpHookSites[i].stock, 4u) != 0) {
            return -2;
        }
    }
    if (mask_out)
        *mask_out = mask;
    return 0;
}

#include "pilot_precapture_backup.inc"

/* --- Helper: rollback a bitmask of hook sites in strict reverse order (3 -> 2 -> 1 -> 0) --- */
static int rollback_hook_sites(const PilotApi *api, uint32_t armed_mask)
{
    int all_ok = 1;
    for (int i = (int)CP_HOOK_SITE_COUNT - 1; i >= 0; --i) {
        if ((armed_mask & (1u << (unsigned)i)) == 0u)
            continue;
        PilotStatus rc = api->cp_mem->patch(kCpHookSites[i].va,
                                            kCpHookSites[i].patch,
                                            kCpHookSites[i].stock,
                                            4u);
        if (rc != PILOT_STATUS_OK) {
            char msg[128];
            snprintf(msg, sizeof(msg), "rollback failed site=%s va=0x%08llx rc=%d",
                     kCpHookSites[i].name, (unsigned long long)kCpHookSites[i].va, (int)rc);
            log_event("ERROR", "HOOK_ROLLBACK_FAIL", msg);
            all_ok = 0;
        }
    }
    return all_ok;
}

static int restore_partial_hook_deploy(const PilotApi *api, uint32_t original_mask)
{
    uint32_t mask = 0u;
    int known = inspect_hook_sites(api, &mask) == 0;
    if (known) {
        (void)rollback_hook_sites(api, mask & ~original_mask);
        known = inspect_hook_sites(api, &mask) == 0;
    }
    const int restored = known && mask == original_mask;
    pthread_mutex_lock(&g_state_lock);
    g_hook_mask = known ? mask : CP_HOOK_ALL_MASK;
    g_hooks_installed = g_hook_mask != 0u;
    if (!restored)
        g_safety_locked = 1;
    pthread_mutex_unlock(&g_state_lock);
    return restored;
}

/* --- Stage A..C: Ensure Stage 4 CP RAM hooks are cleanly deployed & armed --- */
static int ensure_cp_hooks_armed(const PilotApi *api, uint32_t headroom,
                                 uint32_t *newly_armed_mask_out, char *err_out, size_t err_cap)
{
    *newly_armed_mask_out = 0u;
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch) {
        snprintf(err_out, err_cap, "cp_mem patch API missing");
        return 0;
    }

    uint32_t cur_mask = 0;
    if (inspect_hook_sites(api, &cur_mask) != 0) {
        snprintf(err_out, err_cap, "unexpected bytes at CP hook sites");
        return 0;
    }

    /* Re-arming while the hooks are still installed must not re-run the cave
     * deploy: the state block has been written by the hooks since arming, so it
     * no longer matches the initial pattern and the deploy is rejected as
     * foreign. That is what produced five CP_HOOK_DEPLOY_FAIL entries on device
     * after a disarm that kept the hooks for drain. The hooks being installed is
     * itself proof the cave is ours, so only refresh the header here. */
    if (g_hooks_installed && cur_mask == CP_HOOK_ALL_MASK) {
        /* The hooks are live, but that only proves the branch sites; the slot
         * they jump into still has to hold our blob. Skipping this check would
         * let a corrupted slot be armed into without notice. */
        uint8_t blob_cur[CP_HOOKS_CODE_SIZE];
        if (api->cp_mem->read((uint64_t)CP_HOOKS_CODE_BASE, blob_cur, sizeof(blob_cur)) != PILOT_STATUS_OK) {
            snprintf(err_out, err_cap, "re-arm: cannot read code slot 0x%08x", (unsigned)CP_HOOKS_CODE_BASE);
            return 0;
        }
        if (memcmp(blob_cur, CP_HOOKS_A6700_BLOB, CP_HOOKS_CODE_SIZE) != 0) {
            snprintf(err_out, err_cap, "re-arm: code slot 0x%08x no longer holds the Stage-4 blob", (unsigned)CP_HOOKS_CODE_BASE);
            return 0;
        }
        uint8_t state_buf[CP_STATE_TOTAL_BYTES];
        if (api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, state_buf, sizeof(state_buf)) != PILOT_STATUS_OK) {
            snprintf(err_out, err_cap, "re-arm: cannot read CP state cave");
            return 0;
        }
        if (classify_cp_state(state_buf) != CP_STATE_STAGE4) {
            snprintf(err_out, err_cap, "re-arm: CP state magic PRC4 missing");
            return 0;
        }
        uint32_t stale_tok = count_active_tokens(state_buf);
        if (stale_tok != 0u) {
            char rmsg[128];
            snprintf(rmsg, sizeof(rmsg), "re-arm blocked: %u residual VDF token(s) active",
                     (unsigned)stale_tok);
            log_event("WARN", "CP_RESIDUAL_TOKENS_BLOCK", rmsg);
            snprintf(err_out, err_cap, "%s", rmsg);
            return 0;
        }
        uint8_t hdr16[16];
        wr_u32_le(hdr16, 0x00u, CP_HOOKS_STATE_MAGIC);
        wr_u32_le(hdr16, 0x04u, CP_HOOK_ALL_MASK);
        wr_u32_le(hdr16, 0x08u, headroom);
        wr_u32_le(hdr16, 0x0Cu, 2u);
        if (memcmp(hdr16, state_buf, sizeof(hdr16)) == 0) {
            log_event("INFO", "CP_HOOKS_REUSED", "hooks and matching state header retained");
            return 1;
        }
        if (api->cp_mem->write((uint64_t)CP_HOOKS_STATE_BASE, hdr16, sizeof(hdr16)) != PILOT_STATUS_OK) {
            snprintf(err_out, err_cap, "failed to refresh CP state header on re-arm");
            return 0;
        }
        log_event("INFO", "CP_HOOKS_REUSED", "hooks already installed; state header refreshed, cave left as is");
        return 1;
    }

    /* Stage A: Data state block at CP_HOOKS_STATE_BASE (320 B) */
    uint8_t state_buf[CP_STATE_TOTAL_BYTES];
    if (api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, state_buf, sizeof(state_buf)) != PILOT_STATUS_OK) {
        snprintf(err_out, err_cap, "failed to read CP state block");
        return 0;
    }
    enum cp_state_kind state_kind = classify_cp_state(state_buf);
    if (state_kind == CP_STATE_FOREIGN) {
        describe_foreign_cp_state(state_buf, err_out, err_cap);
        return 0;
    }

    if (cur_mask == 0u && state_kind == CP_STATE_EMPTY) {
        /* Fresh init: zero all 320 B (header + 32-slot VDF token ring) and set header */
        memset(state_buf, 0, sizeof(state_buf));
        wr_u32_le(state_buf, 0x00u, CP_HOOKS_STATE_MAGIC);
        wr_u32_le(state_buf, 0x04u, CP_HOOK_ALL_MASK); /* prequeue|vdf_split|raw_pressure|lamp_filter */
        wr_u32_le(state_buf, 0x08u, headroom);
        wr_u32_le(state_buf, 0x0Cu, 2u);         /* min_keep = 2 */
        if (api->cp_mem->write((uint64_t)CP_HOOKS_STATE_BASE, state_buf, sizeof(state_buf)) != PILOT_STATUS_OK) {
            snprintf(err_out, err_cap, "failed to init CP state block");
            return 0;
        }
        uint8_t state_chk[16];
        if (api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, state_chk, sizeof(state_chk)) != PILOT_STATUS_OK ||
            memcmp(state_chk, state_buf, 16u) != 0) {
            snprintf(err_out, err_cap, "CP state block readback mismatch");
            return 0;
        }
    } else {
        /* Fail closed if residual un-claimed VDF tokens remain in the 32-slot ring. */
        uint32_t stale_tok = (state_kind == CP_STATE_STAGE4) ? count_active_tokens(state_buf) : 0u;
        if (stale_tok != 0u) {
            char rmsg[128];
            snprintf(rmsg, sizeof(rmsg), "re-arm blocked: %u residual VDF token(s) active",
                     (unsigned)stale_tok);
            log_event("WARN", "CP_RESIDUAL_TOKENS_BLOCK", rmsg);
            snprintf(err_out, err_cap, "%s", rmsg);
            return 0;
        }
        /* Hooks or state already initialized: update only flags + headroom */
        uint8_t hdr16[16];
        wr_u32_le(hdr16, 0x00u, CP_HOOKS_STATE_MAGIC);
        wr_u32_le(hdr16, 0x04u, CP_HOOK_ALL_MASK);
        wr_u32_le(hdr16, 0x08u, headroom);
        wr_u32_le(hdr16, 0x0Cu, 2u);
        if (api->cp_mem->write((uint64_t)CP_HOOKS_STATE_BASE, hdr16, sizeof(hdr16)) != PILOT_STATUS_OK) {
            snprintf(err_out, err_cap, "failed to update CP state header");
            return 0;
        }
    }

    /* Stage B: Executable .text code slot 0x00551200 (752 B, XN=0) BEFORE arming any branch hooks */
    uint8_t cave_cur[CP_HOOKS_CODE_SIZE];
    if (api->cp_mem->read((uint64_t)CP_HOOKS_CODE_BASE, cave_cur, sizeof(cave_cur)) != PILOT_STATUS_OK) {
        snprintf(err_out, err_cap, "failed to read code slot 0x%08x", (unsigned)CP_HOOKS_CODE_BASE);
        return 0;
    }
    if (!cave_is_blob(cave_cur)) {
        if (memcmp(cave_cur, CP_HOOKS_STOCK_CAVE, CP_HOOKS_CODE_SIZE) != 0) {
            snprintf(err_out, err_cap, "foreign bytes in code slot 0x%08x", (unsigned)CP_HOOKS_CODE_BASE);
            return 0;
        }
        /* Stage B (R5): Write the 752 B executable slot in <=256 B chunks to keep each CP IRQ-off window <~5us */
        static const size_t kChunkMax = 256u;
        for (size_t off = 0; off < CP_HOOKS_CODE_SIZE; off += kChunkMax) {
            size_t len = CP_HOOKS_CODE_SIZE - off;
            if (len > kChunkMax)
                len = kChunkMax;
            PilotStatus prc = api->cp_mem->patch((uint64_t)CP_HOOKS_CODE_BASE + (uint64_t)off,
                                                 CP_HOOKS_STOCK_CAVE + off,
                                                 CP_HOOKS_A6700_BLOB + off,
                                                 len);
            if (prc != PILOT_STATUS_OK) {
                snprintf(err_out, err_cap, "UIPC v4 code slot chunk @+%u failed rc=%d",
                         (unsigned)off, (int)prc);
                return 0;
            }
        }
        uint8_t cave_chk[CP_HOOKS_CODE_SIZE];
        if (api->cp_mem->read((uint64_t)CP_HOOKS_CODE_BASE, cave_chk, sizeof(cave_chk)) != PILOT_STATUS_OK ||
            !cave_is_blob(cave_chk)) {
            snprintf(err_out, err_cap, "code slot readback mismatch");
            return 0;
        }
        {
            char cmsg[144];
            snprintf(cmsg, sizeof(cmsg),
                     "%u B Stage-4 Thumb-2 hooks verified @ 0x%08x (.text XN=0, <=256B chunks)",
                     (unsigned)CP_HOOKS_CODE_SIZE, (unsigned)CP_HOOKS_CODE_BASE);
            log_event("INFO", "CP_CODE_CAVE_LOADED", cmsg);
        }
    }

    /* Stage C: Arm all 4-byte branch hooks in strict safe order (raw_pressure->lamp_filter->vdf_token->prequeue) */
    uint32_t newly_armed = 0u;
    for (size_t i = 0; i < CP_HOOK_SITE_COUNT; ++i) {
        if ((cur_mask & (1u << i)) != 0u)
            continue;
        PilotStatus rc = api->cp_mem->patch(kCpHookSites[i].va,
                                            kCpHookSites[i].stock,
                                            kCpHookSites[i].patch,
                                            4u);
        if (rc != PILOT_STATUS_OK) {
            const int restored = restore_partial_hook_deploy(api, cur_mask);
            snprintf(err_out, err_cap, "hook %s failed rc=%d; %s",
                     kCpHookSites[i].name, (int)rc, restored ? "restored" : "unconfirmed");
            return 0;
        }
        newly_armed |= (1u << i);
    }

    /* Final verification: all hooks must be armed (mask == CP_HOOK_ALL_MASK) */
    uint32_t after_mask = 0u;
    if (inspect_hook_sites(api, &after_mask) != 0 || after_mask != CP_HOOK_ALL_MASK) {
        snprintf(err_out, err_cap, "post-arm hook mask mismatch (0x%x)", (unsigned)after_mask);
        (void)restore_partial_hook_deploy(api, cur_mask);
        return 0;
    }

    *newly_armed_mask_out = newly_armed;
    pthread_mutex_lock(&g_state_lock);
    g_hooks_installed = 1;
    g_hook_mask = after_mask;
    pthread_mutex_unlock(&g_state_lock);

    if (newly_armed != 0u) {
        char msg[128];
        snprintf(msg, sizeof(msg), "armed mask=0x%x newly=0x%x reserve_units=%u max_frames=%u",
                 (unsigned)after_mask, (unsigned)newly_armed,
                 (unsigned)(headroom & 0xffffu), (unsigned)(headroom >> 16u));
        log_event("INFO", "CP_HOOKS_ARMED", msg);
    }
    return 1;
}

/* --- Guarded Stage 4 Arm / Disarm Controller --- */
static int native_photo_dial(const PilotApi *api, uintptr_t base);
static int memory_recall_ap_is_idle(const PilotApi *api, uintptr_t base, int slot);
static int memory_shutter_idle(const PilotApi *api, uintptr_t base);
static int memory_recall_is_idle(const PilotApi *api, uintptr_t base, int slot);

static int precap_live_update_is_idle(const PilotApi *api, uintptr_t base)
{
    uint8_t cp_switch[4];
    return memory_shutter_idle(api, base) &&
           api->cp_mem->read(CP_VA_SWITCH_S1, cp_switch, sizeof(cp_switch)) == PILOT_STATUS_OK &&
           rd_u32_le(cp_switch, 0u) == 0u;
}

static int apply_cp_precap_state_impl(int want_arm, int restore_mechanical,
                                      const struct stage4_config *cfg_in,
                                      char *toast_out, size_t toast_cap, int recall_dial,
                                      const uint8_t *expected_gate)
{
    const PilotApi *api;
    const struct precap_i18n *t;
    int safe_stop, locked, ready, uipc_ok;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    safe_stop = g_safe_stop;
    locked = g_safety_locked;
    ready = g_safety_ready;
    uipc_ok = g_uipc_v4_ok;
    t = ui_str();
    pthread_mutex_unlock(&g_state_lock);

    if (safe_stop) {
        snprintf(toast_out, toast_cap, "%s", t->toast_safe_stop_active);
        log_event("WARN", "CP_APPLY_REFUSED", "SAFE_STOP active");
        return 0;
    }
    if (!uipc_ok) {
        snprintf(toast_out, toast_cap, "%s", t->toast_need_cp_base_arm);
        log_event("WARN", "CP_APPLY_REFUSED", "CP UIPC v4 base not installed");
        return 0;
    }
    if (locked || !ready) {
        snprintf(toast_out, toast_cap, "%s", t->toast_safety_lock_arm);
        log_event("WARN", "CP_APPLY_REFUSED", "safety self-test not ready or locked");
        return 0;
    }
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch) {
        snprintf(toast_out, toast_cap, "%s", t->toast_cp_api_missing);
        log_event("ERROR", "CP_APPLY_ERR", "cp_mem read/write/patch API missing");
        return 0;
    }

    /* When turning OFF, allow immediate disarm of G+0xF0..0xF3 even if queue is draining!
     * (Hooks remain armed so in-flight kind==2 frames complete safely without double VDF.) */
    if (!want_arm) {
        static const uint8_t kZero4[4] = { 0, 0, 0, 0 };
        uint8_t before[4] = { 0, 0, 0, 0 };
        uint8_t verify[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
        uintptr_t sbase;
        pthread_mutex_lock(&g_state_lock);
        sbase = g_appfw_base;
        pthread_mutex_unlock(&g_state_lock);

        /* Do not clear the trigger bit between a press and its release: the
         * stock release message is keyed to that bit. Keep the gate open and
         * retry from the idle poll once the shutter transaction is over. */
        if (sbase && !memory_shutter_idle(api, sbase)) {
            log_event("INFO", "PRECAP_DISARM_DEFERRED",
                      "half-press active; capture gate kept for the stock release");
            return 0;
        }

        (void)api->cp_mem->read(CP_VA_G_F0, before, sizeof(before));
        PilotStatus w_rc = api->cp_mem->write(CP_VA_G_F0, kZero4, sizeof(kZero4));
        PilotStatus v_rc = (w_rc == PILOT_STATUS_OK)
                           ? api->cp_mem->read(CP_VA_G_F0, verify, sizeof(verify))
                           : PILOT_STATUS_IO;
        if (w_rc != PILOT_STATUS_OK || v_rc != PILOT_STATUS_OK ||
            memcmp(verify, kZero4, sizeof(kZero4)) != 0) {
            log_event("ERROR", "PRECAP_DISARM_FAIL", "failed to zero G_F0..3");
            snprintf(toast_out, toast_cap, "%s", t->toast_off_write_err);
            return 0;
        }
        pthread_mutex_lock(&g_state_lock);
        g_precap_armed = 0;
        g_precap_gate_lost = 0;
        g_menu_options[0].value = 0;
        memset(g_last_gf, 0, sizeof(g_last_gf));
        pthread_mutex_unlock(&g_state_lock);
        g_precap_cp_restart_pending = 0;
        g_reconcile_idle_ticks = 0u;
        g_reconcile_last_u = 0u;
        g_raw_freed_ok = 0;
        {
            char msg[160];
            snprintf(msg, sizeof(msg), "G_F0..3 %02x%02x%02x%02x -> 00000000 (hooks kept for safe drain)",
                     before[0], before[1], before[2], before[3]);
            log_event("INFO", "PRECAP_DISARMED", msg);
        }

        g_fix.ready_ms = 0;
        g_fix.published = 0;
        g_fix.stable = 0;
        g_fix.last_reg = 0;
        g_fix.last_cur = 0;
        log_event("INFO", "FIX_PUBLISH_PENDING",
                  "session closed; publishing the owed count before the hooks are restored");

        /* Fix for the dead shutter after a session: once the drain finishes, take
         * the module fully out of CP.
         *
         * On device, turning pre-capture off left the hooks installed with
         * G_F0..3 zeroed and the next shutter press did nothing, while the CP
         * inflight counter (0x01986610, now known to be the 0x1007 payload rather
         * than a plain flag) stayed at 1. Because the hooks are still patched
         * into the capture path, the module cannot be excluded as the cause.
         * Restoring stock removes that possibility entirely. This is exactly the
         * operation the operator performs by hand as "Unhook CP RAM"; automating
         * it with an idle wait is stricter than asking them to press it, because
         * we refuse to do it while anything looks busy.
         */
        int restored_stock = 0;
        {
            int idle = 0;
            for (int i = 0; i < 50; ++i) {
                uint8_t c2[48], pl2[56], st2[CP_STATE_TOTAL_BYTES];
                if (api->cp_mem->read(CP_VA_CTRL, c2, sizeof(c2)) != PILOT_STATUS_OK ||
                    api->cp_mem->read(CP_VA_RAW_POOL_FULL, pl2, sizeof(pl2)) != PILOT_STATUS_OK)
                    break;
                const int st_ok = api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, st2,
                                                    sizeof(st2)) == PILOT_STATUS_OK;
                if (rd_u32_le(c2, 0x1Cu) == 0u && rd_u32_le(c2, 0x0Cu) == 0u &&
                    rd_u32_le(pl2, 0x2Cu) == 0u &&
                    (!st_ok || count_active_tokens(st2) == 0u)) {
                    idle = 1;
                    break;
                }
                sleep_ms(100u);
            }
            if (idle && (g_fix.pending || g_fix.deferred)) {
                /* A count is still owed: keep the flush site alive until it has
                 * been published, otherwise the owed 0x1007 never goes out. */
                log_event("INFO", "FIX_UNHOOK_DEFERRED",
                          "count still pending; unhook postponed until it is published");
                idle = 0;
            }
            if (idle) {
                uint8_t tail4[4] = { 0 };
                if (api->cp_mem->read(CP_VA_TAIL, tail4, sizeof(tail4)) == PILOT_STATUS_OK) {
                    char lm[96];
                    snprintf(lm, sizeof(lm), "lamp_filtered_cnt=%u",
                             (unsigned)rd_u32_le(tail4, 0u));
                    log_event("INFO", "LAMP_FILTER_STATS", lm);
                }
                g_fix.pending = 0;
                g_fix.deferred = 0;
                char uh[128];
                if (unhook_cp_ram_to_stock(uh, sizeof(uh))) {
                    restored_stock = 1;
                    /* Record the inflight counter across the unhook: it is the
                     * 0x1007 payload (floor-guarded, so it never reaches 0) and
                     * it is the prime suspect for a dead shutter. Knowing
                     * whether it is still 1 while the shutter works tells us
                     * whether unhooking is what actually fixes it. */
                    uint8_t inf_a[4] = { 0 };
                    const int inf_ok = api->cp_mem->read(CP_VA_INFLIGHT_CAP, inf_a, sizeof(inf_a))
                                       == PILOT_STATUS_OK;
                    char lm[160];
                    snprintf(lm, sizeof(lm),
                             "pipeline idle after disarm: CP restored to stock (cp_inf=%s)",
                             inf_ok ? ((rd_u32_le(inf_a, 0u) != 0u) ? "1" : "0") : "n/a");
                    log_event("INFO", "PRECAP_UNHOOK_ON_OFF", lm);
                } else {
                    log_event("WARN", "PRECAP_UNHOOK_ON_OFF_FAIL", uh);
                }
            } else {
                log_event("WARN", "PRECAP_UNHOOK_DEFERRED",
                          "pipeline still busy after disarm: hooks kept for drain");
            }
        }
        int restored_shutter = 1;
        if (restore_mechanical) {
            g_shutter_restore_pending = 1;
            restored_shutter = shutter_restore_when_idle(api, sbase);
        } else {
            g_shutter_owned_dial = -1;
            g_shutter_restore_pending = 0;
        }
        /* Tell the operator, once, whether this session left the content
         * registration unfinished.
         *
         * This is the redesign of the post-capture path: the module no longer
         * tries to repair the registration state (writing it was proven to hang
         * the camera twice -- the derived inhibit byte is a load-bearing
         * interlock, not a redundant blocker). What it can do is make the
         * consequence visible at the moment it happens, instead of leaving the
         * user to discover it when PLAY refuses. Cold boot is the only recovery;
         * saying so here is the honest design.
         */
        {
            /* Authoritative model value next to the published slot: "map=0 but
             * slot=1" means the publish step never ran, while "map=1" means the
             * completion never wrote the map. Completely different fixes. */
            uint8_t rs[4] = { 0 }, ra[4] = { 0 }, ih = 0, gs[4] = { 0 };
            uintptr_t base;
            pthread_mutex_lock(&g_state_lock);
            base = g_appfw_base;
            pthread_mutex_unlock(&g_state_lock);
            const int ok = base != 0u &&
                api->memory_read(base + g_reg_set_off, rs, sizeof(rs)) == PILOT_STATUS_OK &&
                api->memory_read(base + g_reg_act_off, ra, sizeof(ra)) == PILOT_STATUS_OK &&
                api->memory_read(base + g_play_gate_off[GATE_INH_START_PLAY], &ih, 1u) == PILOT_STATUS_OK;
            /* Only touch appFw-relative addresses once the base is known; a zero
             * base would otherwise turn these into reads of a near-null VA. */
            if (base != 0u) {
                (void)api->memory_read(base + 0x08D2DFA4u, gs, sizeof(gs));
            }
            uint8_t auxb[4] = { 0 };
            uint32_t aux_v = 0xFFFFFFFFu;
            if (base != 0u &&
                api->memory_read(base + g_reg_set_off + 8u, auxb, sizeof(auxb)) == PILOT_STATUS_OK)
                aux_v = rd_u32_le(auxb, 0u);
            uint8_t tblh[8] = { 0 };
            uint32_t tbl_buckets = 0;
            if (base != 0u &&
                api->memory_read(base + 0x138BDA18u + 8u, tblh, sizeof(tblh)) == PILOT_STATUS_OK)
                tbl_buckets = rd_u32_le(tblh, 0u);
            uint8_t infc[4] = { 0 };
            if (api->cp_mem && api->cp_mem->read)
                (void)api->cp_mem->read(CP_VA_INFLIGHT_CAP, infc, sizeof(infc));
            if (ok && (rd_u32_le(rs, 0u) != 0u || ih != 0u)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "content registration left unfinished: reg_set=%u reg_act=%u aux=%u inh=%u "
                         "cp_inf=%u prov=%u tbl_buckets=%u -> PLAY will be refused until a cold boot "
                         "(no repair attempted: writing these hangs the body)",
                         (unsigned)rd_u32_le(rs, 0u), (unsigned)rd_u32_le(ra, 0u),
                         (unsigned)aux_v, (unsigned)ih, (unsigned)rd_u32_le(infc, 0u),
                         (unsigned)rd_u32_le(gs, 0u), (unsigned)tbl_buckets);
                log_event("WARN", "PRECAP_PLAY_STUCK", msg);
                trace_emit(api, msg);
                snprintf(toast_out, toast_cap, "%s", t->toast_off_stuck);
                return 1;
            }
        }
        if (restored_shutter <= 0)
            snprintf(toast_out, toast_cap, "%s", restored_shutter == 0
                     ? t->toast_shutter_restore_pending : t->toast_shutter_restore_failed);
        else if (restored_stock)
            snprintf(toast_out, toast_cap, "%s", t->toast_off_stock);
        else
            snprintf(toast_out, toast_cap, "%s", t->toast_off_drain);
        return 1;
    }

    const int selected_drive = precap_selected_drive(api);
    if (selected_drive <= 0) {
        snprintf(toast_out, toast_cap, "PreCap: select Hi+ or Hi");
        if (recall_dial < 0)
            log_event("INFO", "PRECAP_DRIVE_REFUSED", "Hi+ or Hi drive required");
        return 0;
    }

    uintptr_t arm_base;
    pthread_mutex_lock(&g_state_lock);
    arm_base = g_appfw_base;
    const int was_armed = g_precap_armed;
    const int was_hooks_installed = g_hooks_installed;
    pthread_mutex_unlock(&g_state_lock);
    if (recall_dial >= 0 && !memory_recall_ap_is_idle(api, arm_base, recall_dial))
        return 0;

    /* Pre-check before arming (R4): ensure TimeshiftQueueController AND RAW pipeline are idle
     * (ctrl.st==0 && ctrl.q==0 && pool.active_ref==0) so no capture frame is mid-flight! */
    uint8_t ctrl[48];
    uint8_t pool[56];
    memset(ctrl, 0, sizeof(ctrl));
    memset(pool, 0, sizeof(pool));
    PilotStatus r_ctrl = api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl));
    PilotStatus r_pool = api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool));
    if (r_ctrl != PILOT_STATUS_OK || r_pool != PILOT_STATUS_OK) {
        log_event("ERROR", "CP_PRECHECK_FAIL", "failed to read TimeshiftQueueController or RAW pool");
        snprintf(toast_out, toast_cap, t->toast_cp_read_err_fmt, (int)r_ctrl, (int)r_pool);
        return 0;
    }
    const struct precap_capacity capacity = precap_capacity_profile(
        api, arm_base, rd_u32_le(pool, 0x24u), selected_drive);
    struct stage4_config effective = *cfg_in;
    const uint32_t capacity_word = precap_capacity_normalize(capacity, &effective);
    if (!capacity_word) {
        snprintf(toast_out, toast_cap, "PreCap: RAW buffer unavailable");
        return 0;
    }
    cfg_in = &effective;
    uint32_t ctrl_st  = rd_u32_le(ctrl, 0x1Cu);
    uint32_t ctrl_q   = rd_u32_le(ctrl, 0x0Cu);
    uint32_t pool_ref = rd_u32_le(pool, 0x2Cu);
    if (ctrl_st != 0u || ctrl_q != 0u || pool_ref != 0u) {
        char msg[128];
        snprintf(msg, sizeof(msg), "refused while pipeline busy st=%u q=%u pool_ref=%u",
                 (unsigned)ctrl_st, (unsigned)ctrl_q, (unsigned)pool_ref);
        log_event("WARN", "CP_BUSY_REFUSED", msg);
        snprintf(toast_out, toast_cap, t->toast_busy_fmt,
                 (unsigned)ctrl_q, (unsigned)pool_ref);
        return 0;
    }

    /* Seed raw_u_base from the current [0x1C]-[0x20] drift when CP and AP SD-write
     * buffers are both idle (e.g. normal RAW shots taken before arming, or re-arming
     * between batches). When AP is still writing, preserve existing raw_u_base on
     * re-arm or start at 0 on fresh arm so live RAW headroom stays protected. */
    if (recall_dial >= 0 && !memory_recall_is_idle(api, arm_base, recall_dial))
        return 0;

    const int selected = shutter_read_enum(api, arm_base, g_shutter_set_off);
    const int actual = shutter_read_enum(api, arm_base, g_shutter_act_off);
    char shutter_msg[96];
    snprintf(shutter_msg, sizeof(shutter_msg), "still(0x04BD) set=%d act=%d generic(0x04B2)=%d",
             selected, actual, shutter_read_enum(api, arm_base, PROP_SHUTTER_TYPE_SET_FALLBACK));
    log_event("INFO", "SHUTTER_ON_ARM", shutter_msg);
    if (selected < 0 || actual < 0 ||
        (selected == SHUTTER_MECHANICAL &&
         (!ap_check_write_idle(api, arm_base, NULL, NULL) ||
          !shutter_set_type(api, arm_base, SHUTTER_ELECTRONIC))) ||
        (selected == SHUTTER_ELECTRONIC && actual != SHUTTER_ELECTRONIC)) {
        snprintf(toast_out, toast_cap, "%s", t->toast_need_eshutter);
        return 0;
    }

    /* v4.2.1 gate: honor the Sony-native timeshift prohibition flag (AP 0x1B3D,
     * appFw .bss 0x08D9BCF0, live-verified 0 in e-shutter stills by the Stage-1
     * RO probe). When the AP marks timeshift prohibited for the current shooting
     * mode (e.g. mechanical shutter), refuse to arm instead of fighting it.
     * If the AP base/property cannot be read, arm as before (gate is additive). */
    {
        uint32_t prohib_val = 0u;
        int prohib_read = 0;
        uintptr_t base;
        pthread_mutex_lock(&g_state_lock);
        base = g_appfw_base;
        pthread_mutex_unlock(&g_state_lock);
        if (api->memory_read && base != 0u) {
            uint8_t pb[4] = { 0, 0, 0, 0 };
            if (api->memory_read(base + AP_BSS_PROHIBITED, pb, sizeof(pb)) == PILOT_STATUS_OK) {
                prohib_val = rd_u32_le(pb, 0u);
                prohib_read = 1;
            }
        }
        {
            uint8_t capb[4] = { 0, 0, 0, 0 };
            uint32_t cap_now = 0u;
            if (api->cp_mem->read(CP_VA_CTX_CAP_MODE, capb, sizeof(capb)) == PILOT_STATUS_OK)
                cap_now = rd_u32_le(capb, 0u);
            char gm[112];
            snprintf(gm, sizeof(gm), "cap=0x%x 1b3d=%s%u",
                     (unsigned)cap_now, prohib_read ? "" : "unread,", (unsigned)prohib_val);
            log_event("INFO", "ARM_GATE", gm);
        }
        if ((prohib_read && prohib_val != 0u) || (recall_dial >= 0 && !prohib_read)) {
            log_event("WARN", "AP_PROHIBITED_REFUSED",
                      "timeshift_prohibited(0x1B3D) set -> arm refused (switch to E-shutter)");
            snprintf(toast_out, toast_cap, "%s", t->toast_mode_prohibited);
            return 0;
        }
    }

    const uint32_t p_alloc_arm = rd_u32_le(pool, 0x1Cu);
    const uint32_t p_free_arm  = rd_u32_le(pool, 0x20u);
    const uint32_t raw_u_arm   = (p_alloc_arm >= p_free_arm) ? (p_alloc_arm - p_free_arm) : 0u;
    uint32_t init_lamp_cnt = 0u;
    uint32_t init_raw_u_base = 0u;
    if (was_hooks_installed) {
        uint8_t prev_tail8[8] = { 0 };
        if (api->cp_mem->read(CP_VA_TAIL, prev_tail8, sizeof(prev_tail8)) == PILOT_STATUS_OK) {
            init_lamp_cnt   = rd_u32_le(prev_tail8, 0u);
            init_raw_u_base = rd_u32_le(prev_tail8, 4u);
        }
    }
    if (ap_check_write_idle(api, arm_base, NULL, NULL))
        init_raw_u_base = raw_u_arm;

    if (!was_armed) {
        uint8_t gate[4];
        if (api->cp_mem->read(CP_VA_G_F0, gate, sizeof(gate)) != PILOT_STATUS_OK ||
            (gate[0] & 0x10u)) {
            snprintf(toast_out, toast_cap, "PreCap: gate unavailable");
            return 0;
        }
    }

    if (was_armed && !g_precap_cp_restart_pending && !precap_live_update_is_idle(api, arm_base)) {
        snprintf(toast_out, toast_cap, "PreCap: release shutter to change settings");
        return 0;
    }

    /* Stages A-C: Ensure Stage 4 CP hooks are armed BEFORE touching G+0xF0..0xF3! */
    uint32_t newly_armed = 0u;
    char hook_err[128];
    hook_err[0] = '\0';
    if (!ensure_cp_hooks_armed(api, capacity_word, &newly_armed, hook_err, sizeof(hook_err))) {
        log_event("ERROR", "CP_HOOK_DEPLOY_FAIL", hook_err);
        pthread_mutex_lock(&g_state_lock);
        g_precap_armed = 0;
        g_menu_options[0].value = 0;
        ++g_err_count;
        pthread_mutex_unlock(&g_state_lock);
        snprintf(toast_out, toast_cap, t->toast_hook_fail_fmt, hook_err);
        return 0;
    }
    /* Refreshing the resident header can succeed before a shutter press blocks
     * the gate write. Reconcile the installed budget on the next idle pass. */
    if (was_armed && g_precap_capacity_word != capacity_word)
        g_precap_capacity_word = 0;
    if (!configure_backup_guard(api, 1)) {
        if (newly_armed && rollback_hook_sites(api, newly_armed)) {
            pthread_mutex_lock(&g_state_lock);
            g_hook_mask &= ~newly_armed;
            g_hooks_installed = g_hook_mask != 0u;
            pthread_mutex_unlock(&g_state_lock);
        }
        log_event("WARN", "CP_BACKUP_GUARD_FAIL", "could not verify backup copy hooks; pre-capture was not armed");
        snprintf(toast_out, toast_cap, "PreCap: backup guard");
        return 0;
    }

    if (!was_armed || g_precap_cp_restart_pending) {
        g_raw_freed_ok = 0; /* a CP restart also clears the CP pool counts */
        char tail_status[128];
        if (!fix_sites_install(api, init_lamp_cnt, init_raw_u_base, tail_status, sizeof(tail_status))) {
            log_event("WARN", "FIX_SITES_ARM_FAIL", tail_status);
            snprintf(toast_out, toast_cap, "PreCap: RAW state");
            return 0;
        }
        log_event("INFO", "FIX_SITES_ARMED", tail_status);
    }

    /* Stage D: Arm G+0xF0..0xF3 LAST, with readback verify & full rollback on failure */
    uint8_t before[4] = { 0, 0, 0, 0 };
    if (recall_dial >= 0 && !memory_recall_is_idle(api, arm_base, recall_dial)) {
        /* The shutter may have been pressed while CP RAM was being prepared.
         * Leave the installed hooks idle and retry after the shot drains. */
        return 0;
    }
    if (was_armed && !g_precap_cp_restart_pending && !precap_live_update_is_idle(api, arm_base)) {
        log_event("INFO", "PRECAP_UPDATE_DEFERRED", "shutter active; existing trigger retained");
        snprintf(toast_out, toast_cap, "PreCap: release shutter to change settings");
        return 0;
    }
    if (precap_selected_drive(api) != selected_drive) {
        snprintf(toast_out, toast_cap, "PreCap: drive changed during enable");
        log_event("INFO", "PRECAP_DRIVE_ARM_DEFERRED", "native drive changed before gate write");
        return 0;
    }
    if (api->cp_mem->read(CP_VA_G_F0, before, sizeof(before)) != PILOT_STATUS_OK ||
        (!was_armed && (before[0] & 0x10u)) ||
        (expected_gate && memcmp(before, expected_gate, sizeof(before)) != 0)) {
        snprintf(toast_out, toast_cap, "PreCap: gate unavailable");
        return 0;
    }
    if (!(before[0] & 0x10u)) {
        uint8_t mode_word[4] = { (uint8_t)selected_drive, 0, 0, 0 };
        if (api->cp_mem->write(CP_VA_ARMED_DRIVE, mode_word, sizeof(mode_word)) != PILOT_STATUS_OK ||
            (recall_dial >= 0 && !memory_recall_ap_is_idle(api, arm_base, recall_dial)))
            return 0;
    }
    if (precap_read_armed_drive(api) != selected_drive || precap_selected_drive(api) != selected_drive)
        return 0;
    if (recall_dial >= 0) {
        uint8_t prohibited[4];
        if (shutter_read_enum(api, arm_base, g_shutter_set_off) != SHUTTER_ELECTRONIC ||
            shutter_read_enum(api, arm_base, g_shutter_act_off) != SHUTTER_ELECTRONIC ||
            api->memory_read(arm_base + AP_BSS_PROHIBITED, prohibited, sizeof(prohibited)) != PILOT_STATUS_OK ||
            rd_u32_le(prohibited, 0u) != 0u ||
            !memory_recall_ap_is_idle(api, arm_base, recall_dial))
            return 0;
    }

    uint8_t target[4];
    compute_target_gf(1, cfg_in, target);
    const int first_recall = recall_dial >= 0 && !was_armed;
    const int preserve_trigger = first_recall || (before[0] & 0x10u);
    PilotStatus w_rc = api->cp_mem->write(CP_VA_G_F0, target, sizeof(target));
    uint8_t verify[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    PilotStatus v_rc = (w_rc == PILOT_STATUS_OK || preserve_trigger)
                       ? api->cp_mem->read(CP_VA_G_F0, verify, sizeof(verify))
                       : PILOT_STATUS_IO;

    const int gate_verified = v_rc == PILOT_STATUS_OK &&
        memcmp(verify, target, sizeof(target)) == 0;
    /* A native press can consume the new trigger before UIPC returns. Even
     * if its reply was lost, clearing the trigger here can drop the release. */
    if (preserve_trigger && !gate_verified) {
        if (v_rc == PILOT_STATUS_OK && memcmp(verify, before, sizeof(verify)) == 0) {
            log_event("WARN", first_recall ? "PRECAP_RECALL_UNCHANGED" : "PRECAP_UPDATE_DEFERRED",
                      "write had no effect; retry when idle");
            return 0;
        }
        pthread_mutex_lock(&g_state_lock);
        g_safety_locked = 1;
        ++g_err_count;
        pthread_mutex_unlock(&g_state_lock);
        log_event("ERROR", first_recall ? "PRECAP_RECALL_UNVERIFIED" : "PRECAP_UPDATE_UNVERIFIED",
                  "trigger and hooks preserved for the native release; further writes locked");
        ui_toast("PreCap: restart camera", 3500u);
        return 0;
    }
    if (!gate_verified) {
        static const uint8_t kZero4[4] = { 0, 0, 0, 0 };
        (void)api->cp_mem->write(CP_VA_G_F0, kZero4, sizeof(kZero4));
        const int gate_off = api->cp_mem->read(CP_VA_G_F0, verify, sizeof(verify)) == PILOT_STATUS_OK &&
                             memcmp(verify, kZero4, sizeof(verify)) == 0;
        /* A failed reply can follow an effective write. Leave the capture
         * hooks and backup guards in place until the gate is proven off. */
        const int rolled_back = gate_off && rollback_hook_sites(api, newly_armed);
        pthread_mutex_lock(&g_state_lock);
        if (!rolled_back) {
            g_safety_locked = 1;
        } else {
            g_hook_mask &= ~newly_armed;
            g_hooks_installed = g_hook_mask != 0u;
        }
        g_precap_armed = 0;
        memset(g_last_gf, 0, sizeof(g_last_gf));
        g_menu_options[0].value = 0;
        ++g_err_count;
        pthread_mutex_unlock(&g_state_lock);
        log_event("ERROR", "CP_GF0_WRITE_FAIL",
                  rolled_back ? "gate verified off; rolled back new capture hooks"
                              : "rollback unconfirmed; capture changes locked");
        snprintf(toast_out, toast_cap, "%s", rolled_back ? t->toast_write_err_off
                                                         : "Power off, remove card");
        return 0;
    }

    if ((first_recall && !memory_recall_ap_is_idle(api, arm_base, recall_dial)) ||
        (preserve_trigger && w_rc != PILOT_STATUS_OK))
        log_event("INFO", first_recall ? "PRECAP_RECALL_COMMITTED" : "PRECAP_UPDATE_COMMITTED",
                  "verified enable retained for the native shutter transaction");

    pthread_mutex_lock(&g_state_lock);
    g_precap_armed = 1;
    g_precap_gate_lost = 0;
    g_menu_options[0].value = 1;
    precap_commit_capacity_locked(api, cfg_in);
    memcpy(g_last_gf, verify, sizeof(g_last_gf));
    pthread_mutex_unlock(&g_state_lock);
    g_precap_capacity_word = capacity_word;
    if (!was_armed)
        g_precap_gate_recovered = 0;
    g_precap_cp_restart_pending = 0;

    {
        char msg[220];
        snprintf(msg, sizeof(msg),
                 "hooks=0x%x headroom=%u G_F0..3 %02x%02x%02x%02x -> %02x%02x%02x%02x (readback OK) armed_drive=%s",
                 CP_HOOK_ALL_MASK, (unsigned)kHeadroomSlots[cfg_in->headroom_idx],
                 before[0], before[1], before[2], before[3],
                 verify[0], verify[1], verify[2], verify[3], selected_drive == 2 ? "Hi" : "Hi+");
        log_event("INFO", "PRECAP_ARMED", msg);
        snprintf(msg, sizeof(msg), "pool=%u frame_units=%u fps_milli=%u reserve_units=%u max_frames=%u range=%s",
                 (unsigned)capacity.pool_units, (unsigned)capacity.units_per_frame, (unsigned)capacity.fps_milli,
                 (unsigned)(capacity_word & 0xffffu), (unsigned)(capacity_word >> 16u),
                 kRangeLogNames[range_idx_from_cfg(cfg_in)]);
        log_event("INFO", "PRECAP_BUFFER_BUDGET", msg);
    }

    ap_view_debug_reset();
    if (!was_armed) {
        g_reconcile_idle_ticks = 0u;
        g_reconcile_last_u = init_raw_u_base;
    }
#ifndef STAGE4_HOST_TEST
    start_raw_reconcile_worker();
#endif

    /* Warn before the operator spends another burst: if the previous session
     * left the content registration unfinished, the next pre-capture will be
     * stuck in exactly the same way and its review will need a reboot too. */
    {
        uintptr_t base;
        pthread_mutex_lock(&g_state_lock);
        base = g_appfw_base;
        pthread_mutex_unlock(&g_state_lock);
        uint8_t rs[4] = { 0 }, ih = 0;
        if (base != 0u &&
            api->memory_read(base + g_reg_set_off, rs, sizeof(rs)) == PILOT_STATUS_OK &&
            api->memory_read(base + g_play_gate_off[GATE_INH_START_PLAY], &ih, 1u) == PILOT_STATUS_OK &&
            (rd_u32_le(rs, 0u) != 0u || ih != 0u)) {
            log_event("WARN", "PRECAP_ARM_WHILE_STUCK",
                      "previous registration still unfinished; in-camera review will also need a reboot (card review is unaffected)");
            trace_emit(api, "[ARM_WHILE_STUCK] previous registration unfinished, review will need reboot");
            snprintf(toast_out, toast_cap, "%s", t->toast_arm_while_stuck);
            return 1;
        }
    }

    snprintf(toast_out, toast_cap, "%s", t->toast_on);
    return 1;
}

static void notify_precap_fn_state(void)
{
#ifndef STAGE4_HOST_TEST
    void (*notify_fn)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, PILOT_UI_NOTIFY_FN_STATE_SYMBOL);
    if (notify_fn)
        notify_fn();
#endif
}

static int apply_cp_precap_state_for_dial(int want_arm, int manual_toggle,
                                          const struct stage4_config *cfg_in,
                                          char *toast_out, size_t toast_cap, int recall_dial,
                                          const uint8_t *expected_gate)
{
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    const PilotApi *api = g_api;
    const uintptr_t base = g_appfw_base;
    const int armed = g_precap_armed;
    const int shown_armed = armed && !g_precap_gate_lost;
    const int disabling = g_disable_requested;
    pthread_mutex_unlock(&g_state_lock);

    if (want_arm && disabling) {
        snprintf(toast_out, toast_cap, "Module stopping");
        pthread_mutex_unlock(&g_cp_lock);
        return 0;
    }
    const int selected = want_arm ? shutter_read_enum(api, base, g_shutter_set_off) : -1;
    const int original_dial = want_arm && selected == SHUTTER_MECHANICAL
        ? native_photo_dial(api, base) : -1;
    int rc;
    if (want_arm && armed && selected != SHUTTER_ELECTRONIC) {
        /* Configuration changes must not switch back after an operator
         * selected mechanical shutter in the camera's own menu. */
        rc = 0;
    } else {
        rc = apply_cp_precap_state_impl(want_arm, manual_toggle && g_shutter_owned_dial >= 0,
                                       cfg_in, toast_out, toast_cap,
                                       recall_dial, expected_gate);
    }
    pthread_mutex_lock(&g_state_lock);
    const int safety_locked = g_safety_locked;
    pthread_mutex_unlock(&g_state_lock);
    if (want_arm) {
        if (original_dial >= 0 && !armed && native_photo_dial(api, base) == original_dial &&
            shutter_read_enum(api, base, g_shutter_set_off) == SHUTTER_ELECTRONIC) {
            g_shutter_owned_dial = original_dial;
            /* A later arm gate can reject a successful model switch. */
            if (!rc && !safety_locked) {
                g_shutter_restore_pending = 1;
                (void)shutter_restore_when_idle(api, base);
            }
        }
        if (rc)
            g_shutter_restore_pending = 0;
    }
#ifndef STAGE4_HOST_TEST
    if (g_shutter_restore_pending)
        start_raw_reconcile_worker();
#endif
    pthread_mutex_lock(&g_state_lock);
    const int state_changed = shown_armed != (g_precap_armed && !g_precap_gate_lost);
    pthread_mutex_unlock(&g_state_lock);
    pthread_mutex_unlock(&g_cp_lock);
    if (state_changed)
        notify_precap_fn_state();
    return rc;
}

static int apply_cp_precap_state(int want_arm, int manual_toggle,
                                 const struct stage4_config *cfg_in,
                                 char *toast_out, size_t toast_cap)
{
    return apply_cp_precap_state_for_dial(want_arm, manual_toggle, cfg_in, toast_out, toast_cap, -1, NULL);
}

/* --- Explicit Unhook CP RAM: Restore 3x4B stock instructions + zero code/state caves --- */
static int unhook_cp_ram_to_stock_impl(char *toast_out, size_t toast_cap)
{
    const PilotApi *api;
    int safe_stop, uipc_ok, armed;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    safe_stop = g_safe_stop;
    uipc_ok = g_uipc_v4_ok;
    armed = g_precap_armed;
    pthread_mutex_unlock(&g_state_lock);

    if (safe_stop) {
        snprintf(toast_out, toast_cap, "Unhook: SAFE_STOP active");
        return 0;
    }
    if (!uipc_ok || !api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write || !api->cp_mem->patch) {
        snprintf(toast_out, toast_cap, "Unhook: CP UIPC v4 unavailable");
        return 0;
    }
    if (armed) {
        snprintf(toast_out, toast_cap, "Turn Pre-Capture OFF first!");
        log_event("WARN", "UNHOOK_REFUSED", "refused while Pre-Capture is ON");
        return 0;
    }

    /* Restore the notification gate as part of going back to 100% stock. */
    {
        char gm[160];
        if (gate_bypass_restore(api, gm, sizeof(gm)))
            log_event("INFO", "CP_1007_GATE_RESTORED", gm);
        else
            log_event("WARN", "CP_1007_GATE_RESTORE_FAIL", gm);
    }

    /* Check G_F0 == 0, controller idle (st==0 && q==0), pool_ref == 0 (R4), and 0 active VDF tokens */
    uint8_t gf[4] = { 0, 0, 0, 0 };
    uint8_t ctrl[48];
    uint8_t pool[56];
    uint8_t state_buf[CP_STATE_TOTAL_BYTES];
    memset(ctrl, 0, sizeof(ctrl));
    memset(pool, 0, sizeof(pool));
    memset(state_buf, 0, sizeof(state_buf));

    if (api->cp_mem->read(CP_VA_G_F0, gf, sizeof(gf)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool)) != PILOT_STATUS_OK ||
        api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, state_buf, sizeof(state_buf)) != PILOT_STATUS_OK) {
        snprintf(toast_out, toast_cap, "Unhook: CP read error");
        return 0;
    }

    if (!is_all_zero(gf, sizeof(gf))) {
        snprintf(toast_out, toast_cap, "Unhook: G_F0 non-zero, turn OFF first");
        log_event("WARN", "UNHOOK_REFUSED", "G_F0..3 non-zero");
        return 0;
    }
    enum cp_state_kind state_kind = classify_cp_state(state_buf);
    if (state_kind == CP_STATE_FOREIGN) {
        char reason[96];
        describe_foreign_cp_state(state_buf, reason, sizeof(reason));
        log_event("WARN", "UNHOOK_REFUSED", reason);
        snprintf(toast_out, toast_cap, "Unhook: CP state occupied");
        return 0;
    }
    uint32_t ctrl_st  = rd_u32_le(ctrl, 0x1Cu);
    uint32_t ctrl_q   = rd_u32_le(ctrl, 0x0Cu);
    uint32_t pool_ref = rd_u32_le(pool, 0x2Cu);
    uint32_t active_tok = state_kind == CP_STATE_STAGE4 ? count_active_tokens(state_buf) : 0u;
    if (ctrl_st != 0u || ctrl_q != 0u || pool_ref != 0u || active_tok != 0u) {
        char msg[160];
        snprintf(msg, sizeof(msg), "refused busy st=%u q=%u pool_ref=%u active_tok=%u",
                 (unsigned)ctrl_st, (unsigned)ctrl_q, (unsigned)pool_ref, (unsigned)active_tok);
        log_event("WARN", "UNHOOK_BUSY_REFUSED", msg);
        snprintf(toast_out, toast_cap, "Unhook: Busy (q=%u ref=%u tok=%u)",
                 (unsigned)ctrl_q, (unsigned)pool_ref, (unsigned)active_tok);
        return 0;
    }

    uint32_t cur_mask = 0u;
    if (inspect_hook_sites(api, &cur_mask) != 0) {
        snprintf(toast_out, toast_cap, "Unhook: unknown hook bytes");
        return 0;
    }

    /* 0. If a deferred count is still pending, retire the flush site first: the
     * cave restore below would otherwise free the code it jumps into. */
    if (g_fix.deferred || g_fix.pending) {
        char rxmsg[128];
        if (fix_sites_restore(api, rxmsg, sizeof(rxmsg)))
            log_event("INFO", "FIX_SITES_RESTORED", rxmsg);
        else
            log_event("WARN", "FIX_SITES_RESTORE_FAIL", rxmsg);
        g_fix.deferred = 0;
        g_fix.pending = 0;
    }

    /* 1. Restore all armed 4-byte branch hooks in strict reverse order (3 -> 2 -> 1 -> 0) */
    if (cur_mask != 0u && !rollback_hook_sites(api, cur_mask)) {
        snprintf(toast_out, toast_cap, "Unhook: hook restore failed!");
        return 0;
    }
    if (!configure_backup_guard(api, 0)) {
        snprintf(toast_out, toast_cap, "Unhook: backup guard restore failed");
        return 0;
    }

    /* 2. Clear state after verifying the capture pipeline is idle. */
    if (state_kind == CP_STATE_STAGE4) {
        const uint8_t zero_state[CP_STATE_TOTAL_BYTES] = { 0 };
        const uint8_t zero_tail[192] = { 0 };
        (void)api->cp_mem->write((uint64_t)CP_HOOKS_STATE_BASE, zero_state, sizeof(zero_state));
        (void)api->cp_mem->write(CP_VA_TAIL, zero_tail, sizeof(zero_tail));
    }
    g_reconcile_idle_ticks = 0u;
    g_reconcile_last_u = 0u;
    g_raw_freed_ok = 0;

    uint32_t post_mask = 0xFFu;
    if (inspect_hook_sites(api, &post_mask) != 0 || post_mask != 0u) {
        snprintf(toast_out, toast_cap, "Unhook: verify failed (0x%x)", (unsigned)post_mask);
        return 0;
    }

    pthread_mutex_lock(&g_state_lock);
    g_hooks_installed = 0;
    g_hook_mask = 0u;
    pthread_mutex_unlock(&g_state_lock);


    /* Another CP core may already be inside the detached 0x4008 hook.
     * Keep the code until CP reloads its own RAM at cold startup. */
    log_event("INFO", "CP_UNHOOK_OK",
              "capture hooks restored; detached code retained until CP reload");
    snprintf(toast_out, toast_cap, "CP capture hooks removed");
    return 1;
}

static int unhook_cp_ram_to_stock(char *toast_out, size_t toast_cap)
{
    int rc;
    pthread_mutex_lock(&g_cp_lock);
    rc = unhook_cp_ram_to_stock_impl(toast_out, toast_cap);
    pthread_mutex_unlock(&g_cp_lock);
    return rc;
}

/* --- Startup verification and stale gate recovery --- */
static void run_startup_selftest_impl(const PilotApi *api)
{
    uintptr_t base = find_appfw_base();
    uint32_t ap_ok = 0;
    uint32_t cp_ok = 0;
    uint32_t hook_mask = 0;
    int uipc_ok = 0;
    int caves_ok = 0;
    int capture_blob = 0;
    int boot_g_read = 0;
    enum cp_state_kind state_kind = CP_STATE_UNAVAILABLE;
    char msg[256];

    snprintf(msg, sizeof(msg), "appFw_base=0x%llx (boot armed=OFF, 0 writes)", (unsigned long long)base);
    log_event("INFO", "SELFTEST_START", msg);

    /* Resolve the PLAY-gate read offsets from the firmware's own getters. */
    resolve_play_field_offsets(api, base);
    resolve_memory_dial(api, base);

    if (base && api->memory_read) {
        for (size_t i = 0; i < sizeof(kApAnchors) / sizeof(kApAnchors[0]); ++i) {
            uint8_t got[8];
            memset(got, 0, sizeof(got));
            PilotStatus rc = api->memory_read(base + kApAnchors[i].offset, got, sizeof(got));
            if (rc == PILOT_STATUS_OK && memcmp(got, kApAnchors[i].expected, 8u) == 0) {
                ++ap_ok;
            } else {
                char hg[20];
                fmt_hex(got, 8u, hg, sizeof(hg));
                snprintf(msg, sizeof(msg), "AP mismatch %s off=0x%llx rc=%d got=%s",
                         kApAnchors[i].name, (unsigned long long)kApAnchors[i].offset, (int)rc, hg);
                log_event("ERROR", "AP_ANCHOR_FAIL", msg);
            }
        }
    } else {
        log_event("ERROR", "AP_BASE_FAIL", "appFw.so base or memory_read unavailable");
    }

    int cp_ready = 0;
    PilotStatus last_rc = PILOT_STATUS_DISABLED;
    if (api->cp_mem && api->cp_mem->read) {
        for (int attempt = 0; attempt < 10; ++attempt) {
            uint8_t probe[16];
            last_rc = api->cp_mem->read(CP_VA_READY_PROBE, probe, sizeof(probe));
            if (last_rc == PILOT_STATUS_OK) {
                cp_ready = 1;
                break;
            }
            sleep_ms(500u);
        }
    }

    uint8_t boot_gf[4] = { 0, 0, 0, 0 };
    if (cp_ready) {
        for (size_t i = 0; i < sizeof(kCpCoreAnchors) / sizeof(kCpCoreAnchors[0]); ++i) {
            uint8_t got[8];
            memset(got, 0, sizeof(got));
            PilotStatus rc = api->cp_mem->read(kCpCoreAnchors[i].va, got, sizeof(got));
            if (rc == PILOT_STATUS_OK && memcmp(got, kCpCoreAnchors[i].stock, 8u) == 0) {
                ++cp_ok;
            } else {
                char hg[20];
                fmt_hex(got, 8u, hg, sizeof(hg));
                snprintf(msg, sizeof(msg), "CP mismatch %s va=0x%08llx rc=%d got=%s",
                         kCpCoreAnchors[i].name, (unsigned long long)kCpCoreAnchors[i].va, (int)rc, hg);
                log_event("ERROR", "CP_ANCHOR_FAIL", msg);
            }
        }

        /* Verify all Stage-4 hook sites are either stock or exact Stage-4 patch */
        if (inspect_hook_sites(api, &hook_mask) == 0) {
            cp_ok += CP_HOOK_SITE_COUNT;
        } else {
            log_event("ERROR", "CP_HOOK_SITE_FAIL", "unexpected bytes at one or more Stage-4 hook sites");
        }

        /* Verify CP UIPC v4 base is installed */
        uint8_t u_hook[4] = { 0 }, u_hdl[8] = { 0 };
        if (api->cp_mem->read(CP_VA_UIPC_HOOK_SITE, u_hook, sizeof(u_hook)) == PILOT_STATUS_OK &&
            api->cp_mem->read(CP_VA_UIPC_HANDLER, u_hdl, sizeof(u_hdl)) == PILOT_STATUS_OK &&
            memcmp(u_hook, kUipcHookPatched, sizeof(u_hook)) == 0 &&
            memcmp(u_hdl, kUipcHandlerHead, sizeof(u_hdl)) == 0) {
            uipc_ok = 1;
        } else {
            char h1[12], h2[20];
            fmt_hex(u_hook, 4u, h1, sizeof(h1));
            fmt_hex(u_hdl, 8u, h2, sizeof(h2));
            snprintf(msg, sizeof(msg), "CP UIPC v4 base NOT installed (0x4A7E52=%s 0xC12D68=%s)", h1, h2);
            log_event("WARN", "CP_UIPC_V4_ABSENT", msg);
        }

        /* Verify executable .text code slot 0x00551200 and state cave CP_HOOKS_STATE_BASE (320 B) */
        uint8_t cave_code[CP_HOOKS_CODE_SIZE];
        uint8_t cave_data[CP_STATE_TOTAL_BYTES];
        int code_ok = 0, data_ok = 0;
        if (api->cp_mem->read((uint64_t)CP_HOOKS_CODE_BASE, cave_code, sizeof(cave_code)) == PILOT_STATUS_OK) {
            capture_blob = memcmp(cave_code, CP_HOOKS_A6700_BLOB, sizeof(cave_code)) == 0;
            code_ok = capture_blob || memcmp(cave_code, CP_HOOKS_STOCK_CAVE, sizeof(cave_code)) == 0;
        }
        if (!code_ok) {
            log_event("ERROR", "CP_CODE_CAVE_DIRTY", "0x00551200 contains unexpected bytes (neither stock nor Stage-4 blob)");
        }
        if (api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, cave_data, sizeof(cave_data)) == PILOT_STATUS_OK) {
            state_kind = classify_cp_state(cave_data);
            data_ok = state_kind != CP_STATE_FOREIGN;
            if (!data_ok) {
                describe_foreign_cp_state(cave_data, msg, sizeof(msg));
                log_event("ERROR", "CP_STATE_CAVE_DIRTY", msg);
            }
        } else {
            log_event("ERROR", "CP_STATE_READ_FAIL", "failed to read CP state block");
        }
        caves_ok = (code_ok && data_ok);

        boot_g_read = api->cp_mem->read(CP_VA_G_F0, boot_gf, sizeof(boot_gf)) == PILOT_STATUS_OK;
    } else {
        snprintf(msg, sizeof(msg), "CP not ready last_rc=%d", (int)last_rc);
        log_event("ERROR", "CP_NOT_READY", msg);
    }

    const uint32_t need_ap = (uint32_t)(sizeof(kApAnchors) / sizeof(kApAnchors[0]));
    const uint32_t need_cp = (uint32_t)(sizeof(kCpCoreAnchors) / sizeof(kCpCoreAnchors[0])) + CP_HOOK_SITE_COUNT;
    const int capture_known = hook_mask == 0u ||
        (hook_mask == CP_HOOK_ALL_MASK && capture_blob && state_kind == CP_STATE_STAGE4);
    int stale_trigger = 0;
    for (size_t i = 0; i < TRIGGER_COUNT; ++i)
        stale_trigger |= boot_gf[1] == kTriggerMaskG_F1[i];
    const int stale_capture = boot_g_read && ((boot_gf[0] & 0x10u) || stale_trigger);
    int legacy_bypass = 0;
    uint8_t notify_gate[2];
    if (uipc_ok && api->cp_mem->read(CP_VA_1007_GATE, notify_gate, sizeof(notify_gate)) == PILOT_STATUS_OK) {
        legacy_bypass = memcmp(notify_gate, kGateBypass, sizeof(notify_gate)) == 0;
        if (!legacy_bypass && memcmp(notify_gate, kGateStock, sizeof(notify_gate)) != 0) {
            snprintf(msg, sizeof(msg), "unexpected gate bytes %02x %02x", notify_gate[0], notify_gate[1]);
            log_event("WARN", "CP_1007_GATE_FOREIGN", msg);
        }
    }
    /* Keep the native press/release transaction intact. Clearing F1 after
     * press can suppress the matching release even though S1 goes low. */
    const int all_ok = ap_ok == need_ap && cp_ok == need_cp && uipc_ok && caves_ok &&
        capture_known && boot_g_read && !stale_capture && !legacy_bypass;
    if (stale_capture || legacy_bypass) {
        snprintf(msg, sizeof(msg), "boot_G=%02x%02x%02x%02x hooks=0x%x legacy_1007=%d (0 writes)",
                 boot_gf[0], boot_gf[1], boot_gf[2], boot_gf[3], (unsigned)hook_mask, legacy_bypass);
        log_event("WARN", "PRECAP_BOOT_RESIDUAL_LOCK", msg);
    }

    pthread_mutex_lock(&g_state_lock);
    g_appfw_base = base;
    g_ap_matched = ap_ok;
    g_cp_matched = cp_ok;
    g_uipc_v4_ok = uipc_ok;
    g_hook_mask = hook_mask;
    g_hooks_installed = (hook_mask == CP_HOOK_ALL_MASK) ? 1 : 0;
    g_safety_ready = all_ok ? 1 : 0;
    g_safety_locked = all_ok ? 0 : 1;
    memcpy(g_last_gf, boot_gf, sizeof(g_last_gf));
    pthread_mutex_unlock(&g_state_lock);

    /* Refresh menu labels/guides now that appFw base and g_lang_off are resolved. */
    apply_ui_language(camera_ui_language());
    const struct precap_i18n *t = ui_str();

    if (all_ok) {
        snprintf(msg, sizeof(msg),
                 "AP=%u/%u CP=%u/%u uipc_v4=1 caves=OK hooks=0x%x boot_G=%02x%02x%02x%02x (OFF) cp_state=%s",
                 (unsigned)ap_ok, (unsigned)need_ap, (unsigned)cp_ok, (unsigned)need_cp,
                 (unsigned)hook_mask, boot_gf[0], boot_gf[1], boot_gf[2], boot_gf[3], kCpStateNames[state_kind]);
        log_event("INFO", "SELFTEST_PASS", msg);
    } else if (stale_capture || legacy_bypass) {
        ui_toast(t->toast_boot_residual, 5000u);
    } else if (ap_ok == need_ap && cp_ok == need_cp && !uipc_ok) {
        log_event("WARN", "SAFETY_LOCK_NO_CP_BASE", "AP/CP anchors OK but CP UIPC v4 base absent -> LOCKED");
        ui_toast(t->toast_need_cp_base_boot, 5000u);
    } else {
        snprintf(msg, sizeof(msg), "AP=%u/%u CP=%u/%u uipc=%d caves=%d -> FAIL-CLOSED LOCK",
                 (unsigned)ap_ok, (unsigned)need_ap, (unsigned)cp_ok, (unsigned)need_cp,
                 uipc_ok, caves_ok);
        log_event("ERROR", "SAFETY_LOCK_ENGAGED", msg);
        ui_toast(t->toast_safety_lock_boot, 5000u);
    }
}

static void run_startup_selftest(const PilotApi *api)
{
    pthread_mutex_lock(&g_cp_lock);
    run_startup_selftest_impl(api);
    pthread_mutex_unlock(&g_cp_lock);
}

/* --- Continuous Read-Only Collector (runtime-only menu toggle) --- */

/* --- v5.3.5-settlesample: read-only AP batch settle observables.
 *
 * The 0x1017 subscription object is registered at ctx+0x2D8 and published to
 * appFw+0x1416ABF0 by 0x34EB738 (0x347CC9C/0x347CCA0 set the slot). Both the
 * callback-slot trio and this object yield the same context; verify the trio so
 * a layout change cannot silently read the wrong memory.
 *
 * Keep the head descriptor's registered/notified and the queue iterator state:
 * that is what decides whether a batch has stopped admitting frames and all
 * in-flight registrations settled. Strictly read only.
 */
#define AP_VA_DISPATCH_OBJECT  0x1416ABF0u
#define AP_VA_SLOT_COUNT       0x1416AA90u
#define AP_VA_SLOT_DATA        0x1416AB20u
#define AP_VA_SLOT_NEXT        0x1416ABF8u
#define AP_CTX_SUBSCRIBE_OFF   0x2D8u
#define AP_CTX_SLOT_COUNT_OFF  0x210u
#define AP_CTX_SLOT_DATA_OFF   0x1E8u
#define AP_CTX_SLOT_NEXT_OFF   0x238u
#define AP_CTX_QUEUE_OFF       0x4D8u


/* v5.3.8: AP capture state lives on the heap, which Pilot's memory_read refuses
 * (it only serves appFw.so PT_LOAD). Use a read-only /proc/self/mem descriptor,
 * the same technique the standalone observer used on real hardware. */
static int ap_pread(uintptr_t address, void *dst, size_t length)
{
    static int fd = -1;
    if (fd < 0)
        fd = open("/proc/self/mem", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t got = pread(fd, dst, length, (off_t)address);
    return got == (ssize_t)length;
}

#define AP_CTX_QUEUE_BYTES 64u

/* Queue layout at ctx+0x4D8 (matches the hardware sampler):
 *   +0x00 current  +0x08 first  +0x10 last  +0x18 node
 *   +0x20 end_current  +0x28 end_first  +0x30 end_last  +0x38 end_node */
static void read_ap_batch_view(const PilotApi *api, uintptr_t base, struct ap_batch_view *out)
{
    (void)api;
    uint8_t b8[8];
    uint64_t obj = 0, ctx;
    uint8_t q[AP_CTX_QUEUE_BYTES];
    uint8_t d[24];
    uint64_t current, first, last, node, end_current, end_first, end_last, end_node;

    memset(out, 0, sizeof(*out));
    if (base == 0u)
        return;
    if (!ap_pread(base + AP_VA_DISPATCH_OBJECT, b8, sizeof(b8)))
        return;
    memcpy(&obj, b8, sizeof(obj));
    if (obj == 0u)
        return;
    ctx = obj - AP_CTX_SUBSCRIBE_OFF;

    /* Slot trio cross-check keeps a layout change from reading the wrong memory. */
    {
        uint64_t s0 = 0, s1 = 0, s2 = 0;
        if (!ap_pread(base + AP_VA_SLOT_COUNT, b8, 8)) return;
        memcpy(&s0, b8, 8);
        if (!ap_pread(base + AP_VA_SLOT_DATA, b8, 8)) return;
        memcpy(&s1, b8, 8);
        if (!ap_pread(base + AP_VA_SLOT_NEXT, b8, 8)) return;
        memcpy(&s2, b8, 8);
        if (s0 != ctx + AP_CTX_SLOT_COUNT_OFF ||
            s1 != ctx + AP_CTX_SLOT_DATA_OFF ||
            s2 != ctx + AP_CTX_SLOT_NEXT_OFF)
            return;
    }

    if (!ap_pread(ctx + AP_CTX_QUEUE_OFF, q, sizeof(q)))
        return;
    memcpy(&current, q + 0x00, 8);
    memcpy(&first, q + 0x08, 8);
    memcpy(&last, q + 0x10, 8);
    memcpy(&node, q + 0x18, 8);
    memcpy(&end_current, q + 0x20, 8);
    memcpy(&end_first, q + 0x28, 8);
    memcpy(&end_last, q + 0x30, 8);
    memcpy(&end_node, q + 0x38, 8);

    out->current = current;
    out->end_current = end_current;
    out->node = node;
    out->end_node = end_node;

    if (current == 0u || end_current == 0u)
        return;                                  /* context not running */

    /* Empty queue: curators agree and no node pending. A non-zero current on an
     * empty queue must not be mistaken for a live descriptor. */
    if (current == end_current && node == end_node) {
        out->valid = 2;                          /* valid, but empty */
        return;
    }
    if (node != end_node || node == 0u)
        return;                                  /* multiple nodes: not our single-batch case */
    if (first != end_first || last != end_last)
        return;                                  /* inconsistent iterator */
    if ((current & 7u) != 0u || end_current <= current ||
        end_current - current != 24u)
        return;                                  /* not exactly one aligned descriptor */
    if (first == 0u || last == 0u || first > current || end_current > last)
        return;                                  /* cursor outside the queue bounds */
    if (!ap_pread(current, d, sizeof(d)))
        return;
    {
        uint8_t d2[24];
        if (!ap_pread(current, d2, sizeof(d2)) || memcmp(d, d2, sizeof(d)) != 0)
            return;                              /* descriptor moved while reading */
    }
    {
        /* Double read: the descriptor, the queue and the slots must all be
         * unchanged across the descriptor read (same discipline as the
         * hardware sampler), otherwise the batch moved under us. */
        uint8_t q2[AP_CTX_QUEUE_BYTES];
        uint8_t s0b[8], s1b[8], s2b[8];
        if (!ap_pread(ctx + AP_CTX_QUEUE_OFF, q2, sizeof(q2)) ||
            memcmp(q, q2, sizeof(q)) != 0)
            return;
        if (!ap_pread(base + AP_VA_SLOT_COUNT, s0b, 8) ||
            !ap_pread(base + AP_VA_SLOT_DATA, s1b, 8) ||
            !ap_pread(base + AP_VA_SLOT_NEXT, s2b, 8))
            return;
        uint64_t t0 = 0, t1 = 0, t2 = 0;
        memcpy(&t0, s0b, 8); memcpy(&t1, s1b, 8); memcpy(&t2, s2b, 8);
        if (t0 != ctx + AP_CTX_SLOT_COUNT_OFF ||
            t1 != ctx + AP_CTX_SLOT_DATA_OFF ||
            t2 != ctx + AP_CTX_SLOT_NEXT_OFF)
            return;
    }
    memcpy(&out->type, d + 0x00, 4);
    memcpy(&out->registered, d + 0x08, 8);
    memcpy(&out->notified, d + 0x10, 8);
    out->valid = 1;
}

static int g_ap_dbg_fail_done = 0;
static void ap_view_debug_reset(void) { g_ap_dbg_fail_done = 0; }

static void read_ap_batch_view_fail_dbg(const PilotApi *api, uintptr_t base)
{
    (void)api;
    if (g_ap_dbg_fail_done || base == 0u)
        return;
    g_ap_dbg_fail_done = 1;
    uint8_t b8[8];
    uint64_t obj = 0, s0 = 0, s1 = 0, s2 = 0;
    int st = 0;
    if (!ap_pread(base + 0x1416ABF0u, b8, 8)) st = 1;
    else memcpy(&obj, b8, 8);
    if (!st) { if (!ap_pread(base + 0x1416AA90u, b8, 8)) st = 2; else memcpy(&s0, b8, 8); }
    if (!st) { if (!ap_pread(base + 0x1416AB20u, b8, 8)) st = 3; else memcpy(&s1, b8, 8); }
    if (!st) { if (!ap_pread(base + 0x1416ABF8u, b8, 8)) st = 4; else memcpy(&s2, b8, 8); }
    uint64_t ctx = obj ? obj - 0x2D8u : 0u;
    uint8_t q[64] = { 0 };
    int qrc = 0;
    if (!st && ctx && !ap_pread(ctx + 0x4D8u, q, sizeof(q))) qrc = 5;
    char m[280];
    snprintf(m, sizeof(m),
             "st=%d obj=0x%llx ctx=0x%llx d0=%lld d1=%lld d2=%lld qrc=%d q=%llx,%llx,%llx,%llx",
             st, (unsigned long long)obj, (unsigned long long)ctx,
             (long long)(s0 - (ctx + 0x210u)), (long long)(s1 - (ctx + 0x1E8u)),
             (long long)(s2 - (ctx + 0x238u)), qrc,
             (unsigned long long)(q[0] | (q[1] << 8)), 0ULL, 0ULL, 0ULL);
    log_event("INFO", "AP_DBG_FAIL", m);
}


struct pipe_snap {
    uint32_t cap_mode;
    int32_t drive_type, drive_speed, frame_mode_source;
    uint32_t d37;
    uint8_t  d30blk[16];   /* full ctx D30..D3F block (d3C = capture ctx mode) */
    uint8_t  gf[4];
    uint32_t ctrl_st, ctrl_q, ctrl_m, ctrl_lim;
    uint32_t ts_en, ts_cnt;
    uint32_t inf;
    uint32_t p_alloc, p_free, p_lim, p_ref;
    uint32_t raw_u_base;
    uint32_t wbuf_cnt;
    uint8_t  wbuf_ok;
    uint32_t raw_freed;
    uint32_t m_6604, m_6608, budget_660c, cnt_6618;
    enum cp_state_kind state_kind;
    uint32_t preq, vdf_pub, vdf_hit, vdf_pass, vdf_ovw, raw_prn, tok;
    uint32_t hi_drop_pub, hi_drop_hit, hi_drop_fail;
    uint8_t  g73_ok, g73;
    uint32_t sess_v[3], sess_p[3]; /* session transition stack entries */
    uint32_t ap_1b3d; /* 0xFFFFFFFF = AP read unavailable */
    uint32_t rx_hits;    /* v5.3.6: CP UIPC receive-loop hits */
    uint8_t rx_ok;       /* v5.3.8: 0 = counter unreadable, not zero */
    struct ap_batch_view ap; /* v5.3.5: AP batch settle observables */
};

struct collect_play_state {
    uint32_t valid;
    uint8_t fields[PLAY_FIELD_COUNT][8];
};

/* --- Capture-window recorder (read only) ---------------------------------
 *
 * 0x011C db_resitration_state is the only registration-related property the
 * firmware exposes, so there is no sibling "finish" value to poll. What can be
 * established offline is *when* the clear happens: after a normal shot the flag
 * must fall back to 0, and after a pre-capture burst it never does. Recording
 * the rising and falling edges with a timestamp turns "stuck at 1" into "the
 * clear never happened at T", which is what localises the missing step.
 *
 * So: on a capture trigger, sample a fixed watch set every WIN_PERIOD_MS for
 * WIN_MS and emit only the fields that changed, tagged by whether pre-capture
 * was armed. Running one normal burst and one pre-capture burst then gives a
 * direct differential, which is the whole point.
 */
struct win_watch {
    const char *label;
    uintptr_t off;      /* appFw-relative, or a CP address when is_cp */
    uint8_t size;       /* 1 or 4 */
    uint8_t is_cp;      /* 1: read through cp_mem (CP image), 0: appFw base + off */
};
#define WIN_WATCH_COUNT 17u
static const struct win_watch kWinWatch[WIN_WATCH_COUNT] = {
    { "reg_set",   0x08D2D3A4u, 4u, 0u },  /* 0x011C {set} */
    { "reg_act",   0x08D2D3A8u, 4u, 0u },  /* 0x011C {act} */
    { "inh",       0x0E2EF818u, 1u, 0u },  /* derived start_playback inhibit */
    { "mode",      0x08D2E298u, 4u, 0u },  /* 0x014D system_mode */
    { "af",        0x08D2E398u, 4u, 0u },
    { "g3",        0x08D356BCu, 1u, 0u },
    { "g4",        0x08D86EBCu, 4u, 0u },
    { "shoot_st",  0x08D2D058u, 4u, 0u },  /* 0x00E8 still_image_shooting_status */
    { "shoot_st2", 0x08D2D068u, 4u, 0u },
    { "excl_78b",  0x08D19958u, 4u, 0u },  /* 0x78B, observed to be 0x42A1 not 1 */
    { "gtype",     0x08D2D59Cu, 4u, 0u },  /* 0x013A content_grouping_type */
    { "gid",       0x08D33CE8u, 4u, 0u },  /* 0x0257 content_info_group_id */
    /* S0: the 0x1007 payload. cp_inf is a CP address (is_cp). */
    { "cp_inf",    (uintptr_t)CP_VA_INFLIGHT_CAP, 4u, 1u },
    /* The mode word the completion function tests at 0x46b30a. 0xaf1bc6 returns
     * the fixed address 0x1684348 (add.w r0,r4,#8 with r4=0x1684340), and the
     * caller reads [r5+8], i.e. this exact word. If it is non-zero the whole
     * 0x1007 block is skipped, which is the behaviour under investigation. */
    { "ctx_mode", (uintptr_t)0x01684350ull, 4u, 1u },
    /* 2026-12-01: the counter cluster around cp_inf, added to answer the one
     * question that decides the fix -- does CP hold the batch's real frame count
     * when it sends 0x1007? 0x01986614 and frame_object+0x5C10 are the stock
     * planned count (reports/2026-11-30-playback-resume/REPORT.md); the sibling
     * word is sampled because the accounting block moves together and the real
     * "delivered" counter may sit next to them. Read-only; nothing is written. */
    { "cp_plan",   (uintptr_t)0x01986614ull, 4u, 1u },
    { "cp_18",     (uintptr_t)0x01986618ull, 4u, 1u },
    { "cp_1C",     (uintptr_t)0x0198661Cull, 4u, 1u },
};

#define WIN_PERIOD_MS  25u
#define WIN_MS         5000u
/* v5.3.3: the three CP counter words change on their own cadence, so a window
 * that also records them reaches the line cap sooner. Raised from 160 to 320 so
 * the registration edge can never be crowded out; a line is ~60 B, well inside
 * TRACE_BYTE_CAP. */
#define WIN_MAX_CHANGES 320u
/* After a window closes, stay quiet for a while: a busy body can keep toggling
 * the trigger and would otherwise open a new 160-line window every burst. */
#define WIN_COOLDOWN_MS 1500u
/* A fixed window can close just after the interesting edge: on device the
 * pre-capture rise landed at +3.1 s of a 5 s window, so only 1.9 s of tail was
 * observed. Extend the deadline whenever something changes, so every recording
 * gets a full settle period after its last edge, and cap the total so one busy
 * window cannot run forever. */
#define WIN_SETTLE_MS  6000u
#define WIN_MAX_MS     30000u
/* Post-window tail watch on the three registration values only. */
#define LATE_MS        60000u
#define LATE_PERIOD_MS 500u

struct win_state {
    int active;
    int kind;               /* 0 = normal, 1 = pre-capture armed */
    unsigned long long start_ms;
    unsigned long long deadline_ms;
    unsigned long long next_sample_ms;
    uint32_t changes;
    uint32_t samples;
    uint8_t last[WIN_WATCH_COUNT][4];
    uint32_t last_valid;
    /* rising-edge detection for the trigger itself */
    uint32_t prev_shoot_st;
    uint32_t prev_ctrl_st;
    uint32_t trigger_armed;
    unsigned long long cooldown_until_ms;
    /* Long tail after a window closes. The normal path clears 0x011C about two
     * seconds after the shot; the pre-capture path was still set 10.9 s later.
     * Watching much longer answers whether it EVER clears, which decides whether
     * the finish is missing outright or merely depends on a later event. */
    int late_active;
    unsigned long long late_until_ms;
    unsigned long long late_next_ms;
    uint32_t late_prev[6];
    uint32_t late_valid;
    uint32_t late_changes;
};

static uint32_t win_rd(const uint8_t *buf, uint8_t size)
{
    return size == 1u ? (uint32_t)buf[0] : rd_u32_le(buf, 0u);
}

static int precap_is_armed(void)
{
    int armed;
    pthread_mutex_lock(&g_state_lock);
    armed = g_precap_armed;
    pthread_mutex_unlock(&g_state_lock);
    return armed;
}

static const char *collect_utc_now(const PilotApi *api)
{
    static _Thread_local char buf[24];
    utc_hhmmss(api, buf, sizeof(buf));
    return buf;
}

static unsigned long long collect_monotonic_ms(void);

struct shutter_trace {
    uintptr_t offsets[5];
    uint32_t last[5];
    uint32_t valid;
    unsigned events;
};

struct collect_ctx {
    struct pipe_snap prev;
    struct collect_play_state play_prev;
    uint32_t play_events;
    int has_prev;
    int capped;
    uint32_t samples;
    uint32_t changes;
    uint32_t consec_err, total_err;
    int aborted;
    uint32_t peak_q, peak_ref, end_q, end_ref, end_tok, end_inf;
    uint32_t vdf_pub, vdf_hit, vdf_ovw, raw_prn;
    int pool_warned;

    /* Registration transition accounting, and the last CP pipeline values so a
     * PLAY verdict line can carry the pipeline state from the same poll. */
    uint32_t reg_rises, reg_falls, reg_last;
    int reg_seen;
    uint32_t last_st, last_q, last_tok, last_ref, last_inf, last_ts;

    /* Burst-grouping watch set (read only). */
    uint8_t group_prev[GROUP_FIELD_COUNT][4];
    uint32_t group_valid;
    int group_has_prev;
    uint32_t group_events;
    uint32_t group_gtype_seen[6];  /* how often each grouping type was observed */
    uint8_t group_last[2][GROUP_FIELD_COUNT][4];  /* [0]=stock burst, [1]=pre-capture */
    uint32_t group_last_valid[2];
    int group_last_seen[2];
    int gate_stock_seen;
    int gate_legacy_seen;
    int gate_unknown_seen;

    /* Capture-window recorder. */
    struct win_state win;
    struct shutter_trace shutter;
};

static void collect_shutter_resolve(const PilotApi *api, uintptr_t base,
                                    struct shutter_trace *trace)
{
    /* 0x1003 and 0x1006 are native button states. 0x015e is the source
     * given to the capture model at execute_cap_seq_i (0x02DFB8A4). */
    static const struct {
        uintptr_t getter;
        uintptr_t storage;
    } fields[] = {
        { 0x02F884E0u, APPFW_MEMORY_S1_OFF },
        { 0x02F88558u, APPFW_MEMORY_S2_OFF },
        { 0x02F6F8D8u, 0x08D2E3B8u },
        { 0x02F6F8ECu, 0x08D2E3BCu },
    };
    if (base == 0u || !api->memory_read)
        return;
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        uint8_t code[20];
        if (api->memory_read(base + fields[i].getter, code, sizeof(code)) == PILOT_STATUS_OK &&
            decode_prop_getter(code, sizeof(code), fields[i].getter) == fields[i].storage)
            trace->offsets[i] = fields[i].storage;
    }
    trace->offsets[4] = g_play_gate_off[GATE_STILL_IMG_SHOOT];
}

static void collect_shutter_state(const PilotApi *api, uintptr_t base,
                                  struct shutter_trace *trace)
{
    if (base == 0u || !api->memory_read || trace->events >= COLLECT_MAX_EVENTS)
        return;
    const unsigned long long ms = collect_monotonic_ms();
    uint32_t values[5] = { 0 };
    uint32_t valid = 0u;
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        uint8_t raw[4];
        if (trace->offsets[i] &&
            api->memory_read(base + trace->offsets[i], raw, sizeof(raw)) == PILOT_STATUS_OK) {
            valid |= 1u << i;
            values[i] = rd_u32_le(raw, 0u);
        }
    }
    if (trace->events && trace->valid == valid && memcmp(trace->last, values, sizeof(values)) == 0)
        return;
    trace->valid = valid;
    memcpy(trace->last, values, sizeof(values));
    ++trace->events;

    char value_text[5][12];
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        if (valid & (1u << i))
            snprintf(value_text[i], sizeof(value_text[i]), "%u", (unsigned)values[i]);
        else
            snprintf(value_text[i], sizeof(value_text[i]), "n/a");
    }
    char line[192];
    snprintf(line, sizeof(line),
             "[SHUTTER] mono_ms=%llu s1=%s s2=%s trigger_set=%s trigger_act=%s shooting=%s",
             ms, value_text[0], value_text[1], value_text[2], value_text[3], value_text[4]);
    trace_emit(api, line);
}

/* --- v5.4.0: publish the real completion count.
 *
 * AP only writes the CP data cave. Once the head descriptor has stopped
 * registering (registered > 0, notified == -1, single descriptor) and has been
 * stable for FIX_SETTLE_SAMPLES, AP writes the packet the flush stub will send:
 *   <u16 header=4><u16 nid=0x1007><u32 seq><u32 tag=0xF000><u32 count>
 * A 5 s timeout revokes `ready` and records HOLD_TIMEOUT; the worst case is the
 * stock behaviour (playback still refused), never a new stall. */
#define FIX_TAIL_BASE      ((uint64_t)CP_HOOKS_STATE_BASE + 0x140ull)
#define FIX_OFF_HELD       0x00u
#define FIX_OFF_SEQ        0x04u
#define FIX_OFF_READY      0x08u
#define FIX_OFF_GEN        0x0Cu
#define FIX_OFF_PACKET     0x18u
#define FIX_OFF_RESULT     0x28u
#define FIX_OFF_CLAIMED    0x30u
#define FIX_OFF_EXITED     0x34u
#define FIX_PING_MS        200u
#define FIX_SETTLE_SAMPLES 4u
#define FIX_TIMEOUT_MS     30000u


static void fix_publish_step(const PilotApi *api, const struct pipe_snap *snap,
                             unsigned long long mono_ms)
{
    uint8_t b8[8] = { 0 };
    uint8_t wr[16];
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write)
        return;
    /* v5.6.0 is a measurement build: nothing is published and nothing pings. */
    return;
    if (!g_precap_armed && !g_fix.pending)
        return;                                  /* nothing armed and nothing owed */

    if (g_fix.done)
        return;

    /* The count is only published once the session is closed: the stock flow
     * settles the batch as part of ending it, and releasing playback while the
     * session is still live crashed the camera on hardware. */
    if (g_precap_armed)
        return;

    /* Confirm a published packet once the stub reports its generation. */
    if (g_fix.published) {
        if (api->cp_mem->read(FIX_TAIL_BASE + FIX_OFF_EXITED, b8, 4) == PILOT_STATUS_OK) {
            uint32_t exited = rd_u32_le(b8, 0);
            if (exited == g_fix.gen) {
                g_fix.done = 1;
                log_event("INFO", "HOLD_SENT", "count published and claimed by CP");
                if (g_fix.deferred && api->cp_mem->patch) {
                    char rxmsg[128];
                    if (fix_sites_restore(api, rxmsg, sizeof(rxmsg)))
                        log_event("INFO", "FIX_SITES_RESTORED", rxmsg);
                    else
                        log_event("WARN", "FIX_SITES_RESTORE_FAIL", rxmsg);
                    g_fix.deferred = 0;
                    g_fix.pending = 0;
                }
                return;
            }
        }
        if (mono_ms - g_fix.last_ping_ms >= FIX_PING_MS) {
            /* A changing value defeats the same-value short circuit in
             * cp_code_patch_locked, so every ping really reaches CP. */
            uint32_t v = (++g_fix.ping_tick & 1u) ? 1u : 2u;
            uint8_t pv[4] = { (uint8_t)v, 0, 0, 0 };
            (void)api->cp_mem->write(FIX_PING_ADDR, pv, sizeof(pv));
            g_fix.last_ping_ms = mono_ms;
        }
        if (mono_ms - g_fix.ready_ms > FIX_TIMEOUT_MS) {
            /* Revoke the packet AND release the hold: otherwise the next batch's
             * stock 0x1007 would be swallowed by an occupied hold stub, turning a
             * batch that would have settled into another stuck one. */
            static const uint8_t zero4[4] = { 0, 0, 0, 0 };
            (void)api->cp_mem->write(FIX_TAIL_BASE + FIX_OFF_READY, zero4, sizeof(zero4));
            (void)api->cp_mem->write(FIX_TAIL_BASE + FIX_OFF_HELD, zero4, sizeof(zero4));
            /* No automatic republish for the same batch, but a later batch with a
             * different registration count must still be able to publish. */
            g_fix.drop_reg = g_fix.last_reg;
            g_fix.drop_cur = g_fix.last_cur;
            g_fix.published = 0;
            g_fix.stable = 0;
            g_fix.last_reg = 0;
            g_fix.done = 0;
            log_event("WARN", "HOLD_TIMEOUT",
                      "no UIPC message within 30 s; batch released, stock behaviour kept");
            if (g_fix.deferred && api->cp_mem->patch) {
                char rxmsg[128];
                if (fix_sites_restore(api, rxmsg, sizeof(rxmsg)))
                    log_event("INFO", "FIX_SITES_RESTORED", rxmsg);
                else
                    log_event("WARN", "FIX_SITES_RESTORE_FAIL", rxmsg);
                g_fix.deferred = 0;
                g_fix.pending = 0;
            }
        }
        return;
    }

    if (snap->ap.valid != 1 || snap->ap.registered == 0u || snap->ap.notified != -1)
        return;
    if (g_fix.drop_cur != 0u && snap->ap.current == g_fix.drop_cur &&
        snap->ap.registered == g_fix.drop_reg)
        return;                              /* same descriptor, same count: already dropped */
    if (snap->ap.registered != g_fix.last_reg || snap->ap.current != g_fix.last_cur) {
        g_fix.last_reg = snap->ap.registered;
        g_fix.last_cur = snap->ap.current;
        g_fix.stable = 0;
        return;
    }
    if (++g_fix.stable < FIX_SETTLE_SAMPLES)
        return;

    /* The sequence id comes from the batch CP already held. */
    if (api->cp_mem->read(FIX_TAIL_BASE + FIX_OFF_SEQ, b8, 4) != PILOT_STATUS_OK)
        return;
    uint32_t seq = rd_u32_le(b8, 0);
    if (seq == 0u) {
        /* cp_inf == 0 means the stock send never ran, so the hold stub never
         * captured the id; CP keeps the last batch id in its own global. */
        uint8_t sid[4] = { 0 };
        if (api->cp_mem->read(0x01986604ull, sid, sizeof(sid)) == PILOT_STATUS_OK)
            seq = rd_u32_le(sid, 0);
    }
    if (seq == 0u)
        return;                                  /* no id means no packet */

    wr[0] = 4; wr[1] = 0;                       /* header */
    wr[2] = 0x07; wr[3] = 0x10;                 /* nid = 0x1007 */
    wr[4] = (uint8_t)seq; wr[5] = (uint8_t)(seq >> 8);
    wr[6] = (uint8_t)(seq >> 16); wr[7] = (uint8_t)(seq >> 24);
    wr[8] = 0x00; wr[9] = 0xF0; wr[10] = 0; wr[11] = 0;   /* tag = 0xF000 */
    /* AP registered exactly as many entries as CP actually sent (7 == 7 on
     * hardware), so its own view is the authoritative count to publish. */
    uint32_t cnt = (uint32_t)snap->ap.registered;
    wr[12] = (uint8_t)cnt; wr[13] = (uint8_t)(cnt >> 8);
    wr[14] = (uint8_t)(cnt >> 16); wr[15] = (uint8_t)(cnt >> 24);

    if (api->cp_mem->write(FIX_TAIL_BASE + FIX_OFF_PACKET, wr, sizeof(wr)) != PILOT_STATUS_OK)
        return;
    g_fix.gen++;
    uint8_t gen[4] = { (uint8_t)g_fix.gen, (uint8_t)(g_fix.gen >> 8),
                       (uint8_t)(g_fix.gen >> 16), (uint8_t)(g_fix.gen >> 24) };
    if (api->cp_mem->write(FIX_TAIL_BASE + FIX_OFF_GEN, gen, sizeof(gen)) != PILOT_STATUS_OK)
        return;
    static const uint8_t one4[4] = { 1, 0, 0, 0 };
    if (api->cp_mem->write(FIX_TAIL_BASE + FIX_OFF_READY, one4, sizeof(one4)) != PILOT_STATUS_OK)
        return;
    g_fix.published = 1;
    g_fix.drop_reg = 0;
    g_fix.drop_cur = 0;
    g_fix.ready_ms = mono_ms;
    {
        char msg[96];
        snprintf(msg, sizeof(msg), "count=%u seq=0x%x waiting for a UIPC message",
                 (unsigned)cnt, (unsigned)seq);
        log_event("INFO", "HOLD_PUBLISHED", msg);
    }
}


static int collect_sample_impl(const PilotApi *api, struct pipe_snap *snap)
{
    uint8_t mode[4], d30[16], pool[56], gf[4], ctrl[48], ts[12];
    uint8_t st320[CP_STATE_TOTAL_BYTES];
    uint8_t inf[4], m04[4], m08[4], bud[4], c18[4];

    memset(snap, 0, sizeof(*snap));
    snap->ap_1b3d = 0xFFFFFFFFu;
    memset(inf, 0, sizeof(inf));
    memset(m04, 0, sizeof(m04));
    memset(m08, 0, sizeof(m08));
    memset(bud, 0, sizeof(bud));
    memset(c18, 0, sizeof(c18));

    PilotStatus r1 = api->cp_mem->read(CP_VA_CTX_CAP_MODE, mode, sizeof(mode));
    PilotStatus r2 = api->cp_mem->read(CP_VA_CTX_D30, d30, sizeof(d30));
    PilotStatus r3 = api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool));
    PilotStatus r4 = api->cp_mem->read(CP_VA_G_F0, gf, sizeof(gf));
    PilotStatus r5 = api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl));
    PilotStatus r6 = api->cp_mem->read(CP_VA_TS_STATE, ts, sizeof(ts));
    uint8_t sess[24];
    memset(sess, 0, sizeof(sess));
    PilotStatus r7 = api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, st320, sizeof(st320));
    (void)api->cp_mem->read(CP_VA_SESS_STACK, sess, sizeof(sess));
    (void)api->cp_mem->read(CP_VA_INFLIGHT_CAP, inf, sizeof(inf));
    (void)api->cp_mem->read(CP_VA_MODE_6604, m04, sizeof(m04));
    (void)api->cp_mem->read(CP_VA_MODE_6608, m08, sizeof(m08));
    (void)api->cp_mem->read(CP_VA_BUDGET_660C, bud, sizeof(bud));
    (void)api->cp_mem->read(CP_VA_CNT_6618, c18, sizeof(c18));
    uint8_t g73b = 0;
    if (api->cp_mem->read(CP_VA_G_73, &g73b, 1u) == PILOT_STATUS_OK) {
        snap->g73_ok = 1u;
        snap->g73 = g73b;
    }

    if (r1 != PILOT_STATUS_OK || r2 != PILOT_STATUS_OK || r3 != PILOT_STATUS_OK ||
        r4 != PILOT_STATUS_OK || r5 != PILOT_STATUS_OK || r6 != PILOT_STATUS_OK ||
        r7 != PILOT_STATUS_OK)
        return 0;

    snap->cap_mode    = rd_u32_le(mode, 0u);
    snap->drive_type = -1;
    snap->drive_speed = -1;
    snap->frame_mode_source = -1;
    uint8_t drive[8];
    if (api->cp_mem->read(CP_VA_DRIVE_TYPE, drive, sizeof(drive)) == PILOT_STATUS_OK) {
        snap->drive_type = (int32_t)rd_u32_le(drive, 0u);
        snap->drive_speed = (int32_t)rd_u32_le(drive, 4u);
    }
    if (api->cp_mem->read(CP_VA_FRAME_MODE_SOURCE, mode, sizeof(mode)) == PILOT_STATUS_OK)
        snap->frame_mode_source = (int32_t)rd_u32_le(mode, 0u);
    snap->d37         = d30[7];
    memcpy(snap->d30blk, d30, sizeof(snap->d30blk));
    snap->sess_v[0] = rd_u32_le(sess, 0u);  snap->sess_p[0] = rd_u32_le(sess, 4u);
    snap->sess_v[1] = rd_u32_le(sess, 8u);  snap->sess_p[1] = rd_u32_le(sess, 12u);
    snap->sess_v[2] = rd_u32_le(sess, 16u); snap->sess_p[2] = rd_u32_le(sess, 20u);
    memcpy(snap->gf, gf, sizeof(snap->gf));
    snap->ctrl_st     = rd_u32_le(ctrl, 0x1Cu);
    snap->ctrl_q      = rd_u32_le(ctrl, 0x0Cu);
    snap->ctrl_m      = rd_u32_le(ctrl, 0x14u);
    snap->ctrl_lim    = rd_u32_le(ctrl, 0x18u);
    snap->ts_en       = ts[4];
    snap->ts_cnt      = rd_u32_le(ts, 0u);
    snap->inf         = rd_u32_le(inf, 0u);
    snap->p_alloc     = rd_u32_le(pool, 0x1Cu);
    snap->p_free      = rd_u32_le(pool, 0x20u);
    snap->p_lim       = rd_u32_le(pool, 0x24u);
    snap->p_ref       = rd_u32_le(pool, 0x2Cu);
    snap->m_6604      = rd_u32_le(m04, 0u);
    snap->m_6608      = rd_u32_le(m08, 0u);
    snap->budget_660c = rd_u32_le(bud, 0u);
    snap->cnt_6618    = rd_u32_le(c18, 0u);
    snap->state_kind  = classify_cp_state(st320);
    if (snap->state_kind == CP_STATE_STAGE4) {
        snap->preq     = rd_u32_le(st320, 0x10u);
        snap->vdf_pub  = rd_u32_le(st320, 0x18u);
        snap->vdf_hit  = rd_u32_le(st320, 0x1Cu);
        snap->vdf_pass = rd_u32_le(st320, 0x20u);
        snap->vdf_ovw  = rd_u32_le(st320, 0x24u);
        snap->raw_prn  = rd_u32_le(st320, 0x28u);
        snap->tok      = count_active_tokens(st320);
        uint8_t rb4[4] = { 0 };
        if (api->cp_mem->read(CP_VA_RAW_U_BASE, rb4, sizeof(rb4)) == PILOT_STATUS_OK)
            snap->raw_u_base = rd_u32_le(rb4, 0u);
        uint8_t hi_drop[12];
        if (api->cp_mem->read(CP_VA_HI_DROP_STATS, hi_drop, sizeof(hi_drop)) == PILOT_STATUS_OK) {
            snap->hi_drop_pub = rd_u32_le(hi_drop, 0u);
            snap->hi_drop_hit = rd_u32_le(hi_drop, 4u);
            snap->hi_drop_fail = rd_u32_le(hi_drop, 8u);
        }
    }

    {
        uintptr_t base;
        pthread_mutex_lock(&g_state_lock);
        base = g_appfw_base;
        pthread_mutex_unlock(&g_state_lock);
        if (api->memory_read && base != 0u) {
            uint8_t pb[4] = { 0, 0, 0, 0 };
            if (api->memory_read(base + AP_BSS_PROHIBITED, pb, sizeof(pb)) == PILOT_STATUS_OK)
                snap->ap_1b3d = rd_u32_le(pb, 0u);
            int wbuf_ok = 0;
            ap_read_wbuf(api, base, &snap->wbuf_cnt, &wbuf_ok);
            snap->wbuf_ok = (uint8_t)(wbuf_ok ? 1u : 0u);
            (void)ap_read_raw_freed(api, base, &snap->raw_freed);
        }
    }
    read_ap_batch_view(api, g_appfw_base, &snap->ap);
    fix_publish_step(api, snap, collect_monotonic_ms());
    if (snap->ap.valid == 0)
        read_ap_batch_view_fail_dbg(api, g_appfw_base);
    return 1;
}

static int collect_sample(const PilotApi *api, struct pipe_snap *snap)
{
    int rc;
    pthread_mutex_lock(&g_cp_lock);
    rc = collect_sample_impl(api, snap);
    pthread_mutex_unlock(&g_cp_lock);
    return rc;
}

static int snap_equal(const struct pipe_snap *a, const struct pipe_snap *b)
{
    return a->cap_mode == b->cap_mode &&
           a->drive_type == b->drive_type && a->drive_speed == b->drive_speed &&
           a->frame_mode_source == b->frame_mode_source &&
           a->d37 == b->d37 &&
           memcmp(a->d30blk, b->d30blk, sizeof(a->d30blk)) == 0 &&
           memcmp(a->sess_v, b->sess_v, sizeof(a->sess_v)) == 0 &&
           memcmp(a->sess_p, b->sess_p, sizeof(a->sess_p)) == 0 &&
           memcmp(a->gf, b->gf, sizeof(a->gf)) == 0 &&
           a->ctrl_st == b->ctrl_st && a->ctrl_q == b->ctrl_q &&
           a->ctrl_m == b->ctrl_m && a->ctrl_lim == b->ctrl_lim &&
           a->ts_en == b->ts_en && a->ts_cnt == b->ts_cnt &&
           a->inf == b->inf &&
           a->p_alloc == b->p_alloc && a->p_free == b->p_free && a->p_lim == b->p_lim && a->p_ref == b->p_ref &&
           a->raw_u_base == b->raw_u_base && a->wbuf_cnt == b->wbuf_cnt && a->wbuf_ok == b->wbuf_ok &&
           a->raw_freed == b->raw_freed &&
           a->m_6604 == b->m_6604 && a->m_6608 == b->m_6608 &&
           a->budget_660c == b->budget_660c && a->cnt_6618 == b->cnt_6618 &&
           a->state_kind == b->state_kind &&
           a->preq == b->preq && a->vdf_pub == b->vdf_pub && a->vdf_hit == b->vdf_hit &&
           a->vdf_pass == b->vdf_pass &&
           a->hi_drop_pub == b->hi_drop_pub && a->hi_drop_hit == b->hi_drop_hit &&
           a->hi_drop_fail == b->hi_drop_fail &&
           a->vdf_ovw == b->vdf_ovw && a->raw_prn == b->raw_prn && a->tok == b->tok &&
           a->g73_ok == b->g73_ok && a->g73 == b->g73 &&
           a->ap_1b3d == b->ap_1b3d &&
           /* v5.3.6: measurement fields must also raise a change event. */
           a->rx_hits == b->rx_hits && a->rx_ok == b->rx_ok &&
           a->ap.valid == b->ap.valid && a->ap.type == b->ap.type &&
           a->ap.registered == b->ap.registered && a->ap.notified == b->ap.notified &&
           a->ap.current == b->ap.current && a->ap.end_current == b->ap.end_current;
}

static unsigned long long collect_monotonic_ms(void)
{
#ifdef STAGE4_HOST_TEST
    extern unsigned long long host_test_collect_ms(void);
    const unsigned long long test_ms = host_test_collect_ms();
    if (test_ms != 0u)
        return test_ms;
#endif
    struct timespec now = { 0 };
    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    return (unsigned long long)now.tv_sec * 1000ull +
           (unsigned long long)now.tv_nsec / 1000000ull;
}


static void collect_emit_line(const PilotApi *api, uint32_t t_ms, const struct pipe_snap *s)
{
    char line[832];
    char apbuf[16];
    if (s->ap_1b3d == 0xFFFFFFFFu)
        snprintf(apbuf, sizeof(apbuf), "n/a");
    else
        snprintf(apbuf, sizeof(apbuf), "%u", (unsigned)s->ap_1b3d);
    char wbufbuf[16];
    if (s->wbuf_ok)
        snprintf(wbufbuf, sizeof(wbufbuf), "%u", (unsigned)s->wbuf_cnt);
    else
        snprintf(wbufbuf, sizeof(wbufbuf), "n/a");
    char rxbuf[12];
    if (s->rx_ok)
        snprintf(rxbuf, sizeof(rxbuf), "%u", (unsigned)s->rx_hits);
    else
        snprintf(rxbuf, sizeof(rxbuf), "ERR");
    char g73buf[8];
    if (s->g73_ok)
        snprintf(g73buf, sizeof(g73buf), "0x%02x", (unsigned)s->g73);
    else
        snprintf(g73buf, sizeof(g73buf), "n/a");
    char d30hex[36];
    fmt_hex(s->d30blk, sizeof(s->d30blk), d30hex, sizeof(d30hex));
    uint32_t p_used = (s->p_alloc >= s->p_free) ? (s->p_alloc - s->p_free) : 0u;
    snprintf(line, sizeof(line),
             "[T=%06ums] mono_ms=%llu cap=0x%x d37=%u d3C=%u d30=%s "
             "G=%02x%02x%02x%02x ctrl=(st=%u,q=%u,m=%u,lim=%u) "
             "ts=(en=%u,cnt=%u) inf=%u pool=(a=%u,f=%u,u=%u,lim=%u,ref=%u) rbase=%u wbuf=%s freed=%u "
             "sess=(v=%u,%u,%u p=%u,%u,%u) "
             "acct=(m04=%u,m08=%u,bud=%u,c18=%u) drive=(type=%d,speed=%d,frame_mode=%d) 1b3d=%s cp_state=%s "
             "s4=(preq=%u,vdf=%u/%u,ovw=%u,prn=%u,tok=%u) pass=%u g73=%s rx=%s "
             "hi_drop=(pub=%u,hit=%u,post_fail=%u) "
             "ap=(ok=%u,type=%u,reg=%llu,ntf=%lld,cur=%llx,end=%llx)",
             (unsigned)t_ms, collect_monotonic_ms(),
             (unsigned)s->cap_mode, (unsigned)s->d37,
             (unsigned)rd_u32_le(s->d30blk, 0xCu), d30hex,
             s->gf[0], s->gf[1], s->gf[2], s->gf[3],
             (unsigned)s->ctrl_st, (unsigned)s->ctrl_q, (unsigned)s->ctrl_m, (unsigned)s->ctrl_lim,
             (unsigned)s->ts_en, (unsigned)s->ts_cnt, (unsigned)s->inf,
             (unsigned)s->p_alloc, (unsigned)s->p_free, (unsigned)p_used, (unsigned)s->p_lim, (unsigned)s->p_ref,
             (unsigned)s->raw_u_base, wbufbuf, (unsigned)s->raw_freed,
             (unsigned)s->sess_v[0], (unsigned)s->sess_v[1], (unsigned)s->sess_v[2],
             (unsigned)s->sess_p[0], (unsigned)s->sess_p[1], (unsigned)s->sess_p[2],
             (unsigned)s->m_6604, (unsigned)s->m_6608,
             (unsigned)s->budget_660c, (unsigned)s->cnt_6618,
             (int)s->drive_type, (int)s->drive_speed, (int)s->frame_mode_source,
             apbuf, kCpStateNames[s->state_kind],
             (unsigned)s->preq, (unsigned)s->vdf_pub, (unsigned)s->vdf_hit,
             (unsigned)s->vdf_ovw, (unsigned)s->raw_prn, (unsigned)s->tok,
             (unsigned)s->vdf_pass, g73buf, rxbuf,
             (unsigned)s->hi_drop_pub, (unsigned)s->hi_drop_hit, (unsigned)s->hi_drop_fail,
             (unsigned)s->ap.valid, (unsigned)s->ap.type,
             (unsigned long long)s->ap.registered, (long long)s->ap.notified,
             (unsigned long long)s->ap.current, (unsigned long long)s->ap.end_current);
    trace_emit(api, line);
}

static void collect_play_factors(const PilotApi *api, uintptr_t base,
                                 unsigned long long ms)
{
    char line[640];
    size_t used = (size_t)snprintf(line, sizeof(line), "[PLAY_BLOCK] mono_ms=%llu blocking=", ms);
    uint32_t unreadable = 0;
    const char *separator = "";
    int any = 0;
    for (size_t i = 0; i < PLAY_GATE_COUNT; ++i) {
        uint8_t bytes[4] = { 0 };
        if (base == 0u || !api->memory_read ||
            api->memory_read(base + g_play_gate_off[i], bytes, kPlayGate[i].size) != PILOT_STATUS_OK) {
            unreadable |= 1u << i;
            continue;
        }
        if (play_gate_blocks(i, bytes)) {
            any = 1;
            line_append(line, sizeof(line), &used, "%s%s(0x%llx=%u)",
                                     separator, kPlayGate[i].label,
                                     (unsigned long long)g_play_gate_off[i],
                                     kPlayGate[i].size == 1u ? (unsigned)bytes[0]
                                                             : (unsigned)rd_u32_le(bytes, 0u));
            separator = ",";
        }
    }
    line_append(line, sizeof(line), &used, "%s unreadable=0x%02x",
                   any ? "" : "none", (unsigned)unreadable);
    trace_emit(api, line);
}

/* The exclusion-rule table the earlier probe compared against. Kept read-only
 * and reported separately: the selector namespace is NOT the property-id space,
 * and the per-rule "inhibited value" constants were never verified against the
 * firmware, so this is evidence of last resort, not a gate decision. */
static void collect_exclusion_table(const PilotApi *api, uintptr_t base,
                                    unsigned long long ms)
{
    char line[640];
    size_t used = (size_t)snprintf(line, sizeof(line), "[PLAY_EXCL] mono_ms=%llu nonzero=", ms);
    uint32_t unreadable = 0;
    const char *separator = "";
    int any = 0;
    for (size_t i = 0; i < sizeof(kPlayFactors) / sizeof(kPlayFactors[0]); ++i) {
        const uintptr_t offset = AP_EXCLUSION_ACTIVE_OFF + kPlayFactors[i].selector * AP_EXCLUSION_STRIDE;
        uint8_t bytes[4];
        if (api->memory_read(base + offset, bytes, sizeof(bytes)) != PILOT_STATUS_OK) {
            unreadable |= 1u << i;
            continue;
        }
        const uint32_t value = rd_u32_le(bytes, 0u);
        if (value != 0u && value != 0x80000000u) {
            any = 1;
            line_append(line, sizeof(line), &used, "%s%04x:%08x",
                                     separator, (unsigned)kPlayFactors[i].selector, (unsigned)value);
            separator = ",";
        }
    }
    line_append(line, sizeof(line), &used, "%s unreadable=0x%06x",
                   any ? "" : "none", (unsigned)unreadable);
    trace_emit(api, line);
}

/* Decode the appFw-relative address built by a stock property getter stub.
 *
 * A6700 Ver.2.00 getters are leaf stubs of one of two shapes:
 *   ADRP x0,page ; MOVZ/MOVK x1,off ; ADD x0,x0,#i ; ADD x0,x0,x1 ; RET
 *   ADRP x0,page ; ADD x0,x0,#i ; ADD x0,x0,#i ; ADD x0,x0,#i ; RET
 * `pc` is the appFw-relative address of the first stub byte. Returns 0 when the
 * shape is not recognised, so the caller keeps its literal fallback. */
static uintptr_t decode_prop_getter(const uint8_t *code, size_t len, uintptr_t pc)
{
    uintptr_t x0 = 0;
    uint64_t x1 = 0;
    int have_page = 0;
    for (size_t i = 0; i + 4u <= len; i += 4u) {
        const uint32_t w = rd_u32_le(code, i);
        if ((w & 0x9F000000u) == 0x90000000u) {            /* ADRP x0, page */
            int64_t immlo = (int64_t)((w >> 29) & 3u);
            int64_t immhi = (int64_t)((w >> 5) & 0x7FFFFu);
            int64_t imm = (immhi << 2) | immlo;
            if (imm & (1 << 20))
                imm -= (1 << 21);
            x0 = (uintptr_t)((((int64_t)(pc + i)) & ~(int64_t)0xFFF) + (imm << 12));
            have_page = 1;
            continue;
        }
        if ((w & 0xFF800000u) == 0xD2800000u) {            /* MOVZ x1,#imm16,lsl */
            const uint64_t imm16 = (uint64_t)((w >> 5) & 0xFFFFu);
            const uint64_t hw = (uint64_t)((w >> 21) & 3u);
            x1 = imm16 << (hw * 16u);
            continue;
        }
        if ((w & 0xFF800000u) == 0xF2800000u) {            /* MOVK x1,#imm16,lsl */
            const uint64_t imm16 = (uint64_t)((w >> 5) & 0xFFFFu);
            const uint64_t shift = (uint64_t)((w >> 21) & 3u) * 16u;
            x1 = (x1 & ~(0xFFFFull << shift)) | (imm16 << shift);
            continue;
        }
        if ((w & 0xFF800000u) == 0x91000000u) {            /* ADD x0,x0,#imm12 */
            uint64_t imm12 = (uint64_t)((w >> 10) & 0xFFFu);
            if (((w >> 22) & 3u) == 1u)
                imm12 <<= 12;
            x0 += (uintptr_t)imm12;
            continue;
        }
        if ((w & 0xFFFF03E0u) == 0x8B010000u) {            /* ADD x0,x0,x1 */
            x0 += (uintptr_t)x1;
            continue;
        }
        if (w == 0xD65F03C0u)                              /* RET */
            return have_page ? x0 : 0u;
        return 0u;                                         /* unknown shape */
    }
    return 0u;
}

/* Resolve each gate input's address from the firmware accessor the PLAY handler
 * itself calls. A successful decode always wins over the literal, and a
 * disagreement is logged so firmware drift is visible rather than silent. */
static void resolve_play_field_offsets(const PilotApi *api, uintptr_t base)
{
    init_play_field_offsets();
    if (base == 0u || !api->memory_read)
        return;
    for (size_t i = 0; i <= PLAY_GATE_COUNT; ++i) {
        uint8_t code[28];
        if (api->memory_read(base + kPlayGate[i].accessor, code, sizeof(code)) != PILOT_STATUS_OK) {
            char msg[160];
            snprintf(msg, sizeof(msg), "%s accessor 0x%llx unreadable, using literal 0x%llx",
                     kPlayGate[i].label, (unsigned long long)kPlayGate[i].accessor,
                     (unsigned long long)kPlayGate[i].fallback);
            log_event("WARN", "PLAY_OFF_UNDECODED", msg);
            continue;
        }
        const uintptr_t decoded = decode_prop_getter(code, sizeof(code), kPlayGate[i].accessor);
        if (decoded == 0u) {
            char msg[160];
            snprintf(msg, sizeof(msg), "%s accessor 0x%llx shape unknown, using literal 0x%llx",
                     kPlayGate[i].label, (unsigned long long)kPlayGate[i].accessor,
                     (unsigned long long)kPlayGate[i].fallback);
            log_event("WARN", "PLAY_OFF_UNDECODED", msg);
            continue;
        }
        if (decoded != kPlayGate[i].fallback) {
            char msg[192];
            snprintf(msg, sizeof(msg),
                     "%s accessor 0x%llx -> 0x%llx, literal 0x%llx (using decoded)",
                     kPlayGate[i].label, (unsigned long long)kPlayGate[i].accessor,
                     (unsigned long long)decoded, (unsigned long long)kPlayGate[i].fallback);
            log_event("WARN", "PLAY_OFF_DECODED", msg);
        }
        g_play_gate_off[i] = decoded;
    }

    /* The reconciliation target: property 0x011C's {set,act} pair, taken from
     * the same accessors the firmware's own setter (0x2FC1CB0) calls. */
    {
        static const uintptr_t acc[2] = { PROP_DB_REG_ACCESSOR_SET, PROP_DB_REG_ACCESSOR_ACT };
        uintptr_t *dst[2] = { &g_reg_set_off, &g_reg_act_off };
        static const uintptr_t fb[2] = { PROP_DB_REG_SET_FALLBACK, PROP_DB_REG_ACT_FALLBACK };
        for (size_t k = 0; k < 2u; ++k) {
            uint8_t code[28];
            if (api->memory_read(base + acc[k], code, sizeof(code)) != PILOT_STATUS_OK) {
                char msg[160];
                snprintf(msg, sizeof(msg),
                         "reg_slot%u accessor 0x%llx unreadable, using literal 0x%llx",
                         (unsigned)k, (unsigned long long)acc[k], (unsigned long long)fb[k]);
                log_event("WARN", "PLAY_OFF_UNDECODED", msg);
                continue;
            }
            const uintptr_t decoded = decode_prop_getter(code, sizeof(code), acc[k]);
            if (decoded == 0u) {
                char msg[160];
                snprintf(msg, sizeof(msg),
                         "reg_slot%u accessor 0x%llx shape unknown, using literal 0x%llx",
                         (unsigned)k, (unsigned long long)acc[k], (unsigned long long)fb[k]);
                log_event("WARN", "PLAY_OFF_UNDECODED", msg);
                continue;
            }
            if (decoded != fb[k]) {
                char msg[176];
                snprintf(msg, sizeof(msg),
                         "reg_slot%u accessor 0x%llx -> 0x%llx, literal 0x%llx (using decoded)",
                         (unsigned)k, (unsigned long long)acc[k],
                         (unsigned long long)decoded, (unsigned long long)fb[k]);
                log_event("WARN", "PLAY_OFF_DECODED", msg);
            }
            *dst[k] = decoded;
        }
    }

    /* Still shutter type, same treatment. */
    {
        static const uintptr_t acc[2] = { PROP_STILL_SHUTTER_ACCESSOR_SET,
                                          PROP_STILL_SHUTTER_ACCESSOR_ACT };
        uintptr_t *dst[2] = { &g_shutter_set_off, &g_shutter_act_off };
        for (size_t k = 0; k < 2u; ++k) {
            uint8_t code[28];
            if (api->memory_read(base + acc[k], code, sizeof(code)) != PILOT_STATUS_OK)
                continue;
            const uintptr_t decoded = decode_prop_getter(code, sizeof(code), acc[k]);
            if (decoded != 0u)
                *dst[k] = decoded;
        }
    }

    /* SD writing-buffer image counts (0x0998 slot1 / 0x0999 slot2) and freed RAW units
     * (0x0948), same treatment. */
    {
        static const uintptr_t acc[3] = { PROP_WRITING_BUF_S1_ACCESSOR,
                                          PROP_WRITING_BUF_S2_ACCESSOR,
                                          PROP_RAW_FREED_ACCESSOR };
        uintptr_t *dst[3] = { &g_wbuf_s1_off, &g_wbuf_s2_off, &g_raw_freed_off };
        for (size_t k = 0; k < 3u; ++k) {
            uint8_t code[28];
            if (api->memory_read(base + acc[k], code, sizeof(code)) != PILOT_STATUS_OK)
                continue;
            const uintptr_t decoded = decode_prop_getter(code, sizeof(code), acc[k]);
            if (decoded != 0u)
                *dst[k] = decoded;
        }
    }

    /* Camera system language (0x05EA setting_language), read-only. */
    {
        uint8_t code[28];
        if (api->memory_read(base + PROP_LANG_ACCESSOR, code, sizeof(code)) == PILOT_STATUS_OK) {
            const uintptr_t decoded = decode_prop_getter(code, sizeof(code), PROP_LANG_ACCESSOR);
            if (decoded != 0u)
                g_lang_off = decoded;
        }
    }
}

/* Drive the capture window. Called once per collect poll. */
static void collect_window(const PilotApi *api, uintptr_t base, struct collect_ctx *ctx,
                           uint32_t ctrl_st, uint32_t tok)
{
    if (base == 0u || !api->memory_read)
        return;
    const unsigned long long ms = collect_monotonic_ms();
    uint8_t st_raw[4] = { 0 };
    const uint32_t shoot_st =
        (api->memory_read(base + 0x08D2D058u, st_raw, sizeof(st_raw)) == PILOT_STATUS_OK)
            ? rd_u32_le(st_raw, 0u) : ctx->win.prev_shoot_st;

    /* Tail watch runs outside any window. */
    if (!ctx->win.active && ctx->win.late_active) {
        if (ms >= ctx->win.late_until_ms) {
            char l[176];
            char reg_set[16] = "n/a";
            if (ctx->win.late_valid & 1u)
                snprintf(reg_set, sizeof(reg_set), "%u", (unsigned)ctx->win.late_prev[0]);
            snprintf(l, sizeof(l), "[LATE_END] mono_ms=%llu dur=%llums changes=%u reg_set=%s",
                     ms, ms - (ctx->win.late_until_ms - LATE_MS),
                     (unsigned)ctx->win.late_changes, reg_set);
            trace_emit(api, l);
            ctx->win.late_active = 0;
        }
        if (ms >= ctx->win.late_next_ms) {
            ctx->win.late_next_ms = ms + LATE_PERIOD_MS;
            /* First three are appFw-relative, last three are CP addresses. The CP
             * counters matter here because a capture that never starts looks
             * exactly like a stuck CP queue, and that is a different fault from
             * the registration one. */
            static const uintptr_t late_off[3] = { 0x08D2D3A4u, 0x08D2D3A8u, 0x0E2EF818u };
            static const uint64_t late_cp[3] = { 0x0199176Cull + 0x1Cull,
                                                 0x0198AE7Cull + 0x2Cull,
                                                 0x01986610ull };
            static const char *const late_name[6] = { "reg_set", "reg_act", "inh",
                                                      "cp_st", "cp_ref", "cp_inf" };
            for (size_t i = 0; i < 6u; ++i) {
                uint8_t v[4] = { 0 };
                const uint8_t sz = (i == 2u) ? 1u : 4u;
                const PilotStatus rc = (i < 3u)
                    ? api->memory_read(base + late_off[i], v, sz)
                    : ((api->cp_mem && api->cp_mem->read)
                           ? api->cp_mem->read(late_cp[i - 3u], v, 4u) : PILOT_STATUS_IO);
                if (rc != PILOT_STATUS_OK)
                    continue;
                const uint32_t now = (sz == 1u) ? (uint32_t)v[0] : rd_u32_le(v, 0u);
                const uint32_t bit = 1u << i;
                if (!(ctx->win.late_valid & bit)) {
                    char l[160];
                    snprintf(l, sizeof(l), "[LATE] mono_ms=%llu +%llums %s =%u (first)",
                             ms, ms - (ctx->win.late_until_ms - LATE_MS),
                             late_name[i], (unsigned)now);
                    trace_emit(api, l);
                    ctx->win.late_valid |= bit;
                } else if (now != ctx->win.late_prev[i]) {
                    char l[160];
                    snprintf(l, sizeof(l), "[LATE] mono_ms=%llu +%llums %s %u->%u",
                             ms, ms - (ctx->win.late_until_ms - LATE_MS),
                             late_name[i], (unsigned)ctx->win.late_prev[i], (unsigned)now);
                    trace_emit(api, l);
                    ++ctx->win.late_changes;
                }
                ctx->win.late_prev[i] = now;
            }
        }
    }

    /* Trigger on the rising edge of "a still image is being shot", which both a
     * normal burst and a pre-capture burst produce, or on the CP capture queue
     * starting to move for a pre-capture frame that never sets the AP status. */
    if (!ctx->win.active) {
        const int shoot_rise = (shoot_st != 0u && ctx->win.prev_shoot_st == 0u);
        const int ctrl_rise  = (ctrl_st != 0u && ctx->win.prev_ctrl_st == 0u);
        ctx->win.prev_shoot_st = shoot_st;
        ctx->win.prev_ctrl_st = ctrl_st;
        if (!(shoot_rise || ctrl_rise) || ms < ctx->win.cooldown_until_ms)
            return;
        if (ctx->win.trigger_armed == 0u) {
            /* Note the first trigger of the session once; later ones are normal. */
            ctx->win.trigger_armed = 1u;
        }
        memset(ctx->win.last, 0, sizeof(ctx->win.last));
        ctx->win.last_valid = 0u;
        ctx->win.active = 1;
        ctx->win.kind = precap_is_armed() ? 1 : 0;
        ctx->win.start_ms = ms;
        ctx->win.deadline_ms = ms + WIN_MS;
        ctx->win.next_sample_ms = ms;
        ctx->win.changes = 0u;
        ctx->win.samples = 0u;
        char line[192];
        snprintf(line, sizeof(line), "[WIN_BEGIN] utc=%s mono_ms=%llu kind=%s tok=%u",
                 collect_utc_now(api), ms, ctx->win.kind ? "PRECAP" : "NORMAL", (unsigned)tok);
        trace_emit(api, line);
        return;
    }

    if (ms >= ctx->win.deadline_ms) {
        char line[192];
        snprintf(line, sizeof(line),
                 "[WIN_END] utc=%s mono_ms=%llu kind=%s dur=%llums samples=%u changes=%u",
                 collect_utc_now(api), ms, ctx->win.kind ? "PRECAP" : "NORMAL",
                 ms - ctx->win.start_ms, (unsigned)ctx->win.samples, (unsigned)ctx->win.changes);
        trace_emit(api, line);
        /* Snapshot the grouping state for this window's kind right away. The
         * end-of-session summary never made it into the 2026-11-30 trace because
         * the operator pulled the card while collection was still running, so
         * the decisive comparison was lost. Emitting per window makes the data
         * survive any stopping point. */
        {
            const int k = ctx->win.kind ? 1 : 0;
            if (ctx->group_last_seen[k]) {
                char gs[300];
                int g = snprintf(gs, sizeof(gs), "[GROUP_SNAP] mono_ms=%llu kind=%s",
                                 ms, ctx->win.kind ? "PRECAP" : "NORMAL");
                for (size_t i = 0; i < GROUP_FIELD_COUNT && g > 0 && (size_t)g < sizeof(gs); ++i)
                    g += snprintf(gs + g, sizeof(gs) - (size_t)g, " %s=%u",
                                  kGroupFields[i].label,
                                  (unsigned)rd_u32_le(ctx->group_last[k][i], 0u));
                trace_emit(api, gs);
            }
        }
        ctx->win.active = 0;
        ctx->win.cooldown_until_ms = ms + WIN_COOLDOWN_MS;
        ctx->win.late_active = 1;
        ctx->win.late_until_ms = ms + LATE_MS;
        ctx->win.late_next_ms = ms + LATE_PERIOD_MS;
        ctx->win.late_changes = 0u;
        ctx->win.late_valid = 0u;
        return;
    }
    if (ms < ctx->win.next_sample_ms)
        return;
    ctx->win.next_sample_ms = ms + WIN_PERIOD_MS;
    ++ctx->win.samples;

    uint8_t cur[WIN_WATCH_COUNT][4];
    uint32_t valid = 0;
    memset(cur, 0, sizeof(cur));
    for (size_t i = 0; i < WIN_WATCH_COUNT; ++i) {
        const int is_cp = kWinWatch[i].is_cp != 0u;
        if (is_cp) {
            if (api->cp_mem && api->cp_mem->read &&
                api->cp_mem->read((uint64_t)kWinWatch[i].off, cur[i], kWinWatch[i].size) == PILOT_STATUS_OK)
                valid |= 1u << i;
        } else if (api->memory_read(base + kWinWatch[i].off, cur[i], kWinWatch[i].size) == PILOT_STATUS_OK) {
            valid |= 1u << i;
        }
    }
    if (ctx->win.changes >= WIN_MAX_CHANGES)
        return;
    for (size_t i = 0; i < WIN_WATCH_COUNT; ++i) {
        if (!(valid & (1u << i)))
            continue;
        const uint32_t now = win_rd(cur[i], kWinWatch[i].size);
        if (ctx->win.last_valid & (1u << i)) {
            const uint32_t was = win_rd(ctx->win.last[i], kWinWatch[i].size);
            if (now == was)
                continue;
            char line[160];
            snprintf(line, sizeof(line), "[WIN] mono_ms=%llu +%llums %s %u->%u",
                     ms, ms - ctx->win.start_ms, kWinWatch[i].label,
                     (unsigned)was, (unsigned)now);
            trace_emit(api, line);
            ++ctx->win.changes;
            unsigned long long ext = ms + WIN_SETTLE_MS;
            if (ext > ctx->win.start_ms + WIN_MAX_MS)
                ext = ctx->win.start_ms + WIN_MAX_MS;
            if (ext > ctx->win.deadline_ms)
                ctx->win.deadline_ms = ext;
        } else {
            char line[160];
            snprintf(line, sizeof(line), "[WIN] mono_ms=%llu +%llums %s =%u (first)",
                     ms, ms - ctx->win.start_ms, kWinWatch[i].label, (unsigned)now);
            trace_emit(api, line);
            ++ctx->win.changes;
            unsigned long long ext = ms + WIN_SETTLE_MS;
            if (ext > ctx->win.start_ms + WIN_MAX_MS)
                ext = ctx->win.start_ms + WIN_MAX_MS;
            if (ext > ctx->win.deadline_ms)
                ctx->win.deadline_ms = ext;
        }
        memcpy(ctx->win.last[i], cur[i], kWinWatch[i].size);
        ctx->win.last_valid |= 1u << i;
    }
}
static void collect_group_state(const PilotApi *api, uintptr_t base, struct collect_ctx *ctx)
{
    /* Observe the notification gate across the whole session and BEFORE any
     * early return: the operator turns pre-capture off before stopping the
     * collector, and after the event cap nothing below would run, so a late
     * observation would silently report "not observed". */
    {
        uint8_t gb[2] = { 0 };
        if (api->cp_mem && api->cp_mem->read &&
            api->cp_mem->read(CP_VA_1007_GATE, gb, sizeof(gb)) == PILOT_STATUS_OK) {
            if (memcmp(gb, kGateStock, sizeof(gb)) == 0)
                ctx->gate_stock_seen = 1;
            else if (memcmp(gb, kGateBypass, sizeof(gb)) == 0)
                ctx->gate_legacy_seen = 1;
            else
                ctx->gate_unknown_seen = 1;
        }
    }
    if (ctx->group_events > COLLECT_PLAY_MAX_EVENTS)
        return;

    uint8_t sample[GROUP_FIELD_COUNT][4];
    uint32_t valid = 0;
    memset(sample, 0, sizeof(sample));
    if (base != 0u && api->memory_read) {
        for (size_t i = 0; i < GROUP_FIELD_COUNT; ++i) {
            if (api->memory_read(base + kGroupFields[i].offset, sample[i],
                                 kGroupFields[i].size) == PILOT_STATUS_OK)
                valid |= 1u << i;
        }
    }
    /* Count what was observed on every poll, not only when a line is emitted,
     * so the session summary reflects how long each grouping type was in force. */
    const uint32_t gtype = rd_u32_le(sample[0], 0u);
    if ((valid & 1u) && gtype < 6u)
        ++ctx->group_gtype_seen[gtype];


    /* Keep the last full set per kind so the session can print one direct
     * stock-vs-pre-capture comparison, which is what decides the scatter cause. */
    {
        const int kind = g_precap_armed ? 1 : 0;
        memcpy(ctx->group_last[kind], sample, sizeof(sample));
        ctx->group_last_valid[kind] = valid;
        ctx->group_last_seen[kind] = 1;
    }

    if (ctx->group_has_prev && valid == ctx->group_valid &&
        memcmp(sample, ctx->group_prev, sizeof(sample)) == 0)
        return;

    const int first = !ctx->group_has_prev;
    memcpy(ctx->group_prev, sample, sizeof(sample));
    ctx->group_valid = valid;
    ctx->group_has_prev = 1;
    if (++ctx->group_events > COLLECT_PLAY_MAX_EVENTS) {
        trace_emit(api, "[GROUP_CAP] grouping change-event limit reached");
        return;
    }

    char line[320];
    size_t used = (size_t)snprintf(line, sizeof(line), "[GROUP] utc=%s mono_ms=%llu",
                                   collect_utc_now(api), collect_monotonic_ms());
    for (size_t i = 0; i < GROUP_FIELD_COUNT; ++i) {
        char value[24] = "n/a";
        if (valid & (1u << i))
            (void)snprintf(value, sizeof(value), "%u", (unsigned)rd_u32_le(sample[i], 0u));
        line_append(line, sizeof(line), &used, " %s=%s",
                                 kGroupFields[i].label, value);
    }
    if (valid & 1u)
        line_append(line, sizeof(line), &used, " gtype_name=%s",
                                 group_type_name(gtype));
    if (first)
        line_append(line, sizeof(line), &used, " first=1");
    trace_emit(api, line);
}

static void collect_play_state(const PilotApi *api, uintptr_t base, struct collect_ctx *ctx)
{
    if (ctx->play_events > COLLECT_PLAY_MAX_EVENTS)
        return;

    struct collect_play_state sample = { 0 };
    unsigned long long ms = collect_monotonic_ms();
    if (base != 0u && api->memory_read) {
        for (size_t i = 0; i < PLAY_FIELD_COUNT; ++i) {
            uint8_t bytes[4] = { 0 };
            const uint8_t size = play_field_size(i);
            if (api->memory_read(base + play_field_off(i), bytes, size) == PILOT_STATUS_OK) {
                memcpy(sample.fields[i], bytes, size);
                sample.valid |= 1u << i;
            }
        }
    }
    const struct collect_play_state *prev = &ctx->play_prev;
    if (ctx->play_events != 0u && sample.valid == prev->valid &&
        memcmp(sample.fields, prev->fields, sizeof(sample.fields)) == 0)
        return;

    const int key_down = rd_u32_le(sample.fields[GATE_KEY], 0u) == 1u &&
                         rd_u32_le(prev->fields[GATE_KEY], 0u) != 1u;

    /* Registration transitions: this is the variable the whole diagnosis hangs
     * on, so count both directions rather than only reporting the current value.
     * The 0x1F stand-in means "not sampled yet" and never counts as a rise. */
    if (sample.valid & (1u << PLAY_FIELD_REG_SET)) {
        const uint32_t now_reg = rd_u32_le(sample.fields[PLAY_FIELD_REG_SET], 0u);
        if (ctx->reg_seen && now_reg != ctx->reg_last) {
            if (now_reg > ctx->reg_last)
                ++ctx->reg_rises;
            else
                ++ctx->reg_falls;
        }
        ctx->reg_last = now_reg;
        ctx->reg_seen = 1;
    }

    if (++ctx->play_events > COLLECT_PLAY_MAX_EVENTS) {
        trace_emit(api, "[PLAY_GATE_CAP] playback change-event limit reached");
        return;
    }

    /* Both masks must be derived before ctx->play_prev is overwritten, or the
     * previous mask would alias the current one and a new gate joining the
     * blocking set would never be reported. */
    uint32_t blocking = 0;
    for (size_t i = 0; i < PLAY_GATE_COUNT; ++i)
        if ((sample.valid & (1u << i)) && play_gate_blocks(i, sample.fields[i]))
            blocking |= 1u << i;
    uint32_t blocking_prev = 0;
    for (size_t i = 0; i < PLAY_GATE_COUNT; ++i)
        if ((prev->valid & (1u << i)) && play_gate_blocks(i, prev->fields[i]))
            blocking_prev |= 1u << i;

    ctx->play_prev = sample;

    /* Every sampled field, one consistent read per poll. */
    char utc[24];
    utc_hhmmss(api, utc, sizeof(utc));
    char line[640];
    size_t used = (size_t)snprintf(line, sizeof(line), "[PLAY_GATE] utc=%s mono_ms=%llu",
                                   utc, ms);
    for (size_t i = 0; i < PLAY_FIELD_COUNT; ++i) {
        char value[24] = "n/a";
        if (sample.valid & (1u << i)) {
            if (play_field_size(i) == 1u)
                (void)snprintf(value, sizeof(value), "%u", (unsigned)sample.fields[i][0]);
            else
                (void)snprintf(value, sizeof(value), "%u", (unsigned)rd_u32_le(sample.fields[i], 0u));
        }
        line_append(line, sizeof(line), &used, " %s=%s",
                                 play_field_label(i), value);
    }
    line_append(line, sizeof(line), &used, " blocking=%s",
                             blocking ? "yes" : "no");
    trace_emit(api, line);

    /* The single line that answers "why was PLAY refused right now": every gate
     * input, the registration value, and whether the capture pipeline is idle,
     * read together. Emitted on every press and whenever the blocking set
     * changes, so one session is enough. */
    if (key_down || blocking != blocking_prev) {
        char names[220];
        describe_blocking(blocking, names, sizeof(names));
        char verdict[640];
        snprintf(verdict, sizeof(verdict),
                 "[PLAY_ATTEMPT] utc=%s mono_ms=%llu key=%u blocking=%s reg_set=%u reg_act=%u "
                 "pipe=(st=%u,q=%u,tok=%u,ref=%u,inf=%u,ts=%u) verdict=%s",
                 utc,
                 ms,
                 (unsigned)rd_u32_le(sample.fields[GATE_KEY], 0u),
                 names,
                 (unsigned)rd_u32_le(sample.fields[PLAY_FIELD_REG_SET], 0u),
                 (unsigned)rd_u32_le(sample.fields[PLAY_FIELD_REG_ACT], 0u),
                 (unsigned)ctx->last_st, (unsigned)ctx->last_q, (unsigned)ctx->last_tok,
                 (unsigned)ctx->last_ref, (unsigned)ctx->last_inf, (unsigned)ctx->last_ts,
                 blocking ? "REFUSE" : "ALLOW");
        trace_emit(api, verdict);
        collect_play_factors(api, base, ms);
        collect_exclusion_table(api, base, ms);
    }
}

#include "pilot_precapture_first_trace.inc"

static void collect_run_session(const PilotApi *api, uint32_t max_samples /* 0 = until stop */)
{
    char line[560];
    char utc[40];
    utc[0] = '\0';
    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    struct collect_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    struct first_trace journal = { 0 };

    int armed;
    uint32_t hmask;
    uintptr_t appfw_base;
    struct stage4_config cfg_snap;
    pthread_mutex_lock(&g_state_lock);
    armed = g_precap_armed;
    hmask = g_hook_mask;
    appfw_base = g_appfw_base;
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);
    collect_shutter_resolve(api, appfw_base, &ctx.shutter);

    snprintf(line, sizeof(line), "=== A6700 PreCap Collect Session (%s) ===\n", STAGE4_VERSION);
    if (!start_trace_file(api, line, 1)) {
        log_event("ERROR", "COLLECT_LOG_UNAVAILABLE", "trace could not be opened; previous trace retained if archive failed");
        ui_toast(ui_str()->toast_collect_abort, 4500u);
        return;
    }
    {
        snprintf(line, sizeof(line),
                 "[COLLECT_META] utc=%s mono_ms=%llu armed=%d hooks=0x%x mode=%s time=%s trig=%s headroom=%u",
                 utc[0] ? utc : "no-utc",
                 collect_monotonic_ms(),
                 armed, (unsigned)hmask,
                 kLimitModeChoices[cfg_snap.limit_mode_idx],
                 kPreTimeChoices[cfg_snap.pre_time_idx],
                 kTriggerChoices[cfg_snap.trigger_idx],
                 (unsigned)kHeadroomSlots[cfg_snap.headroom_idx]);
        trace_emit(api, line);
        /* The session header above rewrites the file, which wipes the boot
         * banner written at startup. Re-emit it so every trace is self-contained
         * even when the operator only sends the session that failed. */
        trace_boot_banner(api);

        trace_emit(api, "[RUNBOOK] Reproduce once and retain both current and previous traces and event logs.");

        {
            char map[600];
            size_t u = (size_t)snprintf(map, sizeof(map), "[PLAY_MAP] gate");
            for (size_t i = 0; i < PLAY_GATE_COUNT; ++i)
                u += (size_t)snprintf(map + u, sizeof(map) - u, " %s=0x%llx/%s",
                                      kPlayGate[i].label,
                                      (unsigned long long)g_play_gate_off[i],
                                      kPlayGate[i].size == 1u ? "b" : "w");
            trace_emit(api, map);
            snprintf(map, sizeof(map),
                     "[PLAY_MAP] key=0x%llx reg_set=0x%llx reg_act=0x%llx "
                     "excl_base=0x%llx stride=%u appfw_base=0x%llx",
                     (unsigned long long)g_play_gate_off[GATE_KEY],
                     (unsigned long long)g_reg_set_off,
                     (unsigned long long)g_reg_act_off,
                     (unsigned long long)AP_EXCLUSION_ACTIVE_OFF,
                     (unsigned)AP_EXCLUSION_STRIDE,
                     (unsigned long long)appfw_base);
            trace_emit(api, map);
            /* Grouping watch set, also self-describing. */
            snprintf(map, sizeof(map),
                     "[GROUP_MAP] gtype=0x8d2d59c gid=0x8d33ce8 gnum=0x8d343c8 "
                     "gnum=0x8d343c8 disp=0x8d3832c  (gtype 0=NONE 1=CONTINUATION; disp 0=ON 1=OFF)");
            trace_emit(api, map);
        }
    }

    for (;;) {
        int stop;
        pthread_mutex_lock(&g_state_lock);
        stop = g_collect_stop_req || !g_collect_on || g_safe_stop || g_safety_locked;
        pthread_mutex_unlock(&g_state_lock);
        if (stop)
            break;
        if (max_samples != 0u && ctx.samples >= max_samples)
            break;

        /* Save the CP journal before the other, larger AP/CP reads. */
        first_trace_poll(api, &journal, 0);
        collect_shutter_state(api, appfw_base, &ctx.shutter);

        /* Pipeline first, so the PLAY sample in the same poll can quote the
         * CP state it was taken alongside. */
        struct pipe_snap snap;
        if (collect_sample(api, &snap)) {
            ctx.consec_err = 0;
            if (snap.ctrl_q > ctx.peak_q) ctx.peak_q = snap.ctrl_q;
            if (snap.p_ref > ctx.peak_ref) ctx.peak_ref = snap.p_ref;
            ctx.end_q = snap.ctrl_q;
            ctx.end_ref = snap.p_ref;
            ctx.end_tok = snap.tok;
            ctx.end_inf = snap.inf;
            ctx.vdf_pub = snap.vdf_pub;
            ctx.vdf_hit = snap.vdf_hit;
            ctx.vdf_ovw = snap.vdf_ovw;
            ctx.raw_prn = snap.raw_prn;
            /* Remembered so a PLAY verdict line can carry the pipeline state
             * from the same poll, rather than the previous one. */
            ctx.last_st = snap.ctrl_st;
            ctx.last_q = snap.ctrl_q;
            ctx.last_tok = snap.tok;
            ctx.last_ref = snap.p_ref;
            ctx.last_inf = snap.inf;
            ctx.last_ts = snap.ts_en;

            if (!ctx.pool_warned && snap.p_ref >= POOL_WARN_REFCNT) {
                ctx.pool_warned = 1;
                snprintf(line, sizeof(line), "[POOL_WARN] T=%06ums p_ref=%u lim=%u raw_prune=%u",
                         (unsigned)(ctx.samples * COLLECT_SAMPLE_MS),
                         (unsigned)snap.p_ref, (unsigned)snap.p_lim, (unsigned)snap.raw_prn);
                trace_emit(api, line);
                log_event("WARN", "POOL_PRESSURE_HIGH", line);
            }

            if ((!ctx.has_prev || !snap_equal(&snap, &ctx.prev))) {
                if (ctx.changes < COLLECT_MAX_EVENTS) {
                    ++ctx.changes;
                    collect_emit_line(api, ctx.samples * COLLECT_SAMPLE_MS, &snap);
                } else if (!ctx.capped) {
                    ctx.capped = 1;
                    snprintf(line, sizeof(line),
                             "[COLLECT_CAP] change-event cap %u reached; sampling continues silently",
                             (unsigned)COLLECT_MAX_EVENTS);
                    trace_emit(api, line);
                }
                ctx.prev = snap;
                ctx.has_prev = 1;
            }
        } else {
            ++ctx.consec_err;
            ++ctx.total_err;
            if (ctx.consec_err == 1u || ctx.consec_err >= COLLECT_MAX_CONSEC_ERR) {
                snprintf(line, sizeof(line), "[COLLECT_READ_ERR] s=%u consec=%u",
                         (unsigned)ctx.samples, (unsigned)ctx.consec_err);
                trace_emit(api, line);
            }
            if (ctx.consec_err >= COLLECT_MAX_CONSEC_ERR) {
                ctx.aborted = 1;
                break;
            }
        }

        /* After the pipeline read, so the verdict line quotes this poll. */
        collect_play_state(api, appfw_base, &ctx);
        collect_group_state(api, appfw_base, &ctx);
        /* Same poll: a pre-capture frame can move the CP queue without touching
         * the AP shooting status, so the window recorder watches both. */
        collect_window(api, appfw_base, &ctx, snap.ctrl_st, snap.tok);

        ++ctx.samples;
        /* Keep the full AP/CP sampling rate unchanged. Drain the small
         * first-frame journal between polls while it can still grow. */
        if (journal.session && journal.next < FIRST_TRACE_CAPACITY) {
            for (unsigned ms = 20u; ms < COLLECT_SAMPLE_MS; ms += 20u) {
                sleep_ms(20u);
                first_trace_poll(api, &journal, 0);
            }
            sleep_ms(20u);
        } else {
            sleep_ms(COLLECT_SAMPLE_MS);
        }
    }

    first_trace_poll(api, &journal, 1);
    snprintf(line, sizeof(line),
             "[COLLECT_DONE] status=%s samples=%u events=%u errs=%u peak_q=%u end_q=%u "
             "peak_ref=%u end_ref=%u end_inf=%u vdf=%u/%u ovw=%u prune=%u end_tok=%u "
             "reg_rises=%u reg_falls=%u reg_now=%u "
             "gtype(NONE/CONT/TL/BR/INV)=%u/%u/%u/%u/%u",
             ctx.aborted ? "ERR_ABORT" : "OK",
             (unsigned)ctx.samples, (unsigned)ctx.changes, (unsigned)ctx.total_err,
             (unsigned)ctx.peak_q, (unsigned)ctx.end_q,
             (unsigned)ctx.peak_ref, (unsigned)ctx.end_ref, (unsigned)ctx.end_inf,
             (unsigned)ctx.vdf_pub, (unsigned)ctx.vdf_hit,
             (unsigned)ctx.vdf_ovw, (unsigned)ctx.raw_prn, (unsigned)ctx.end_tok,
             (unsigned)ctx.reg_rises, (unsigned)ctx.reg_falls,
             ctx.reg_seen ? (unsigned)ctx.reg_last : 0u,
             (unsigned)ctx.group_gtype_seen[0], (unsigned)ctx.group_gtype_seen[1],
             (unsigned)ctx.group_gtype_seen[2], (unsigned)ctx.group_gtype_seen[3],
             (unsigned)ctx.group_gtype_seen[4]);
    trace_emit(api, line);

    /* One direct stock-vs-pre-capture comparison, so a single field session
     * answers "why do pre-capture frames not group" instead of needing two. */
    for (int kind = 0; kind < 2; ++kind) {
        if (!ctx.group_last_seen[kind])
            continue;
        char gl[320];
        int n = snprintf(gl, sizeof(gl), "[GROUP_CMP] kind=%s",
                         kind ? "PRECAP" : "NORMAL");
        for (size_t i = 0; i < GROUP_FIELD_COUNT && n > 0 && (size_t)n < sizeof(gl); ++i) {
            n += snprintf(gl + n, sizeof(gl) - (size_t)n, " %s=%u", kGroupFields[i].label,
                          (unsigned)rd_u32_le(ctx.group_last[kind][i], 0u));
        }
        trace_emit(api, gl);
        log_event("INFO", "GROUP_CMP", gl);
    }

    /* Turn the comparison into a verdict, so the operator does not have to
     * translate two numbers into a decision in the field. */
    if (ctx.group_last_seen[0] && ctx.group_last_seen[1]) {
        static const struct { const char *label; const char *when_same; const char *when_differ; } kVerdicts[] = {
            { "prov",      "provisional flag identical: NOT the scatter cause",
                           "pre-capture content is provisional -> scatter cause candidate" },
            { "dgexp",     "group-expand state identical: NOT the cause",
                           "group-expand differs -> runtime display state, zero-write fix likely" },
            { "slideshow", "playback state identical: NOT the cause",
                           "playback state differs -> runtime state, zero-write fix likely" },
        };
        for (size_t v = 0; v < sizeof(kVerdicts) / sizeof(kVerdicts[0]); ++v) {
            for (size_t i = 0; i < GROUP_FIELD_COUNT; ++i) {
                if (strcmp(kGroupFields[i].label, kVerdicts[v].label) != 0)
                    continue;
                const uint32_t a = rd_u32_le(ctx.group_last[0][i], 0u);
                const uint32_t b = rd_u32_le(ctx.group_last[1][i], 0u);
                char vl[240];
                snprintf(vl, sizeof(vl), "[VERDICT] %s NORMAL=%u PRECAP=%u -> %s",
                         kVerdicts[v].label, (unsigned)a, (unsigned)b,
                         (a == b) ? kVerdicts[v].when_same : kVerdicts[v].when_differ);
                trace_emit(api, vl);
                log_event("INFO", "VERDICT", vl);
                break;
            }
        }
    }
    {
        char vl[160];
        snprintf(vl, sizeof(vl),
                 "[VERDICT] 0x1007 gate bytes sampled: stock=%d legacy=%d unknown=%d",
                 ctx.gate_stock_seen, ctx.gate_legacy_seen, ctx.gate_unknown_seen);
        trace_emit(api, vl);
        log_event("INFO", "VERDICT", vl);
    }

    if (ctx.aborted) {
        log_event("ERROR", "COLLECT_ERR_ABORT", line);
        ui_toast(ui_str()->toast_collect_abort, 4500u);
    } else {
        log_event("INFO", "COLLECT_DONE", line);
        /* Never leave the file holding an unreported run of identical lines. */
        trace_flush_repeat(api);
        ui_toast(ui_str()->toast_collect_saved, 3500u);
    }
}

static void *collect_worker(void *unused)
{
    (void)unused;
    const PilotApi *api;
    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    pthread_mutex_unlock(&g_state_lock);
    if (api)
        collect_run_session(api, 0u);
    pthread_mutex_lock(&g_state_lock);
    g_collect_running = 0;
    g_collect_on = 0;
    g_menu_options[4].value = 0;
    pthread_mutex_unlock(&g_state_lock);
    return NULL;
}

static int memory_slot_for_dial(int dial);
static int remember_manual_precap(int dial, int armed);
static void memory_observe_shutter_change(void);
static int save_memory_changes(void);

/* Raise raw_u_base to the RAW units that AP has freed, photo by photo. Runs also while the
 * card writes and during a half-press; no UIPC traffic while AP takes a photo or when the
 * count did not change. Caller holds g_cp_lock. Returns 1=updated raw_u_base, 0=no-op. */
static int raw_base_follow_freed(const PilotApi *api, uintptr_t base)
{
    uint32_t freed;
    if (!g_raw_freed_ok || !ap_read_raw_freed(api, base, &freed) ||
        freed == g_raw_freed_last || ap_is_shooting(api, base))
        return 0;

    uint8_t pool[56], base4[4], st320[CP_STATE_TOTAL_BYTES];
    if (api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_RAW_U_BASE, base4, sizeof(base4)) != PILOT_STATUS_OK ||
        api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, st320, sizeof(st320)) != PILOT_STATUS_OK ||
        classify_cp_state(st320) != CP_STATE_STAGE4)
        return 0;

    const uint32_t p_alloc  = rd_u32_le(pool, 0x1Cu);
    const uint32_t p_free   = rd_u32_le(pool, 0x20u);
    const uint32_t raw_u    = (p_alloc >= p_free) ? (p_alloc - p_free) : 0u;
    const uint32_t cur_base = rd_u32_le(base4, 0u);
    if (freed > raw_u) {
        /* More freed than taken: do not trust the count before the next idle match. */
        g_raw_freed_ok = 0;
        return 0;
    }
    if (freed > cur_base) {
        wr_u32_le(base4, 0u, freed);
        if (api->cp_mem->write(CP_VA_RAW_U_BASE, base4, sizeof(base4)) != PILOT_STATUS_OK)
            return 0;
    }
    g_raw_freed_last = freed;
    return freed > cur_base;
}

/* Reconcile CP raw_u_base (0x01ABD944): photo by photo from the freed RAW count of AP, and in
 * one step once CP capture pipeline and AP SD write buffers are both stably idle. Works
 * identically whether Collect Mode is ON or OFF.
 * Returns: 1=updated raw_u_base, 0=no-op (busy/unchanged/stabilizing), -1=stop worker. */
static int raw_reconcile_step(const PilotApi *api)
{
    int rc = 0;
    pthread_mutex_lock(&g_cp_lock);

    int armed, hooks_inst, safe_stop, locked, uipc_ok;
    uintptr_t base;
    pthread_mutex_lock(&g_state_lock);
    armed      = g_precap_armed;
    const int gate_lost = g_precap_gate_lost;
    hooks_inst = g_hooks_installed;
    safe_stop  = g_safe_stop;
    locked     = g_safety_locked;
    uipc_ok    = g_uipc_v4_ok;
    base       = g_appfw_base;
    pthread_mutex_unlock(&g_state_lock);

    if (safe_stop || locked || !uipc_ok ||
        !api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write) {
        g_reconcile_idle_ticks = 0u;
        rc = -1;
        goto out;
    }
    if (!armed) {
        rc = g_shutter_restore_pending && shutter_restore_when_idle(api, base) == 0 ? 0 : -1;
        goto out;
    }
    if (shutter_read_enum(api, base, g_shutter_set_off) == SHUTTER_MECHANICAL) {
        char toast[160];
        memory_observe_shutter_change();
        if (apply_cp_precap_state(0, 0, NULL, toast, sizeof(toast))) {
            log_event("INFO", "PRECAP_SHUTTER_CHANGED", "native shutter stopped capture; stored intent retained");
            rc = -1;
        }
        goto out;
    }
    if (!hooks_inst || gate_lost) {
        g_reconcile_idle_ticks = 0u;
        goto out;
    }

    if (raw_base_follow_freed(api, base)) {
        rc = 1;
        goto out;
    }

    /* Check local AP state first: the rest runs only when AP neither shoots nor writes. */
    uint32_t wbuf_total = 0u;
    int wbuf_known = 0;
    if (!ap_check_write_idle(api, base, &wbuf_total, &wbuf_known)) {
        g_reconcile_idle_ticks = 0u;
        goto out;
    }

    uint8_t ctrl[48];
    uint8_t pool[56];
    uint8_t base4[4] = { 0 };
    if (api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_RAW_U_BASE, base4, sizeof(base4)) != PILOT_STATUS_OK) {
        g_reconcile_idle_ticks = 0u;
        goto out;
    }

    const uint32_t ctrl_st  = rd_u32_le(ctrl, 0x1Cu);
    const uint32_t ctrl_q   = rd_u32_le(ctrl, 0x0Cu);
    const uint32_t pool_ref = rd_u32_le(pool, 0x2Cu);
    if (ctrl_st != 0u || ctrl_q != 0u || pool_ref != 0u) {
        g_reconcile_idle_ticks = 0u;
        goto out;
    }

    const uint32_t p_alloc  = rd_u32_le(pool, 0x1Cu);
    const uint32_t p_free   = rd_u32_le(pool, 0x20u);
    const uint32_t p_lim    = rd_u32_le(pool, 0x24u);
    const uint32_t raw_u    = (p_alloc >= p_free) ? (p_alloc - p_free) : 0u;
    const uint32_t cur_base = rd_u32_le(base4, 0u);
    if (raw_u == cur_base) {
        g_reconcile_idle_ticks = 0u;
        g_reconcile_last_u = raw_u;
        /* Nothing is in use now, so a correct AP count has the same value. */
        g_raw_freed_ok = ap_read_raw_freed(api, base, &g_raw_freed_last) &&
                         g_raw_freed_last == raw_u;
        goto out;
    }

    /* Verify CP Stage-4 state magic is intact and 0 VDF tokens remain active. */
    uint8_t st320[CP_STATE_TOTAL_BYTES];
    if (api->cp_mem->read((uint64_t)CP_HOOKS_STATE_BASE, st320, sizeof(st320)) != PILOT_STATUS_OK ||
        classify_cp_state(st320) != CP_STATE_STAGE4 ||
        count_active_tokens(st320) != 0u) {
        g_reconcile_idle_ticks = 0u;
        goto out;
    }

    if (g_reconcile_idle_ticks == 0u || raw_u != g_reconcile_last_u) {
        g_reconcile_last_u = raw_u;
        g_reconcile_idle_ticks = 1u;
        goto out;
    }

    ++g_reconcile_idle_ticks;
    const uint32_t need_ticks = wbuf_known ? RAW_RECONCILE_IDLE_TICKS : RAW_RECONCILE_FALLBACK_TICKS;
    if (g_reconcile_idle_ticks < need_ticks)
        goto out;

    uint8_t new_base4[4];
    wr_u32_le(new_base4, 0u, raw_u);
    if (api->cp_mem->write(CP_VA_RAW_U_BASE, new_base4, sizeof(new_base4)) == PILOT_STATUS_OK) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "raw_u_base %u -> %u (a=%u f=%u lim=%u wbuf=%s%u)",
                 (unsigned)cur_base, (unsigned)raw_u,
                 (unsigned)p_alloc, (unsigned)p_free, (unsigned)p_lim,
                 wbuf_known ? "" : "n/a,", (unsigned)wbuf_total);
        log_event("INFO", "RAW_BASE_RECONCILED", msg);
        rc = 1;
    }
    g_reconcile_idle_ticks = 0u;

out:
    pthread_mutex_unlock(&g_cp_lock);
    return rc;
}

static void *raw_reconcile_worker(void *unused)
{
    (void)unused;
    for (;;) {
        const PilotApi *api;
        pthread_mutex_lock(&g_state_lock);
        api = g_api;
        pthread_mutex_unlock(&g_state_lock);

        if (raw_reconcile_step(api) < 0) {
            pthread_mutex_lock(&g_cp_lock);
            pthread_mutex_lock(&g_state_lock);
            if ((g_precap_armed || g_shutter_restore_pending) &&
                !g_safe_stop && !g_safety_locked && g_uipc_v4_ok) {
                pthread_mutex_unlock(&g_state_lock);
                pthread_mutex_unlock(&g_cp_lock);
                sleep_ms(RAW_RECONCILE_POLL_MS);
                continue;
            }
            g_reconcile_running = 0;
            pthread_mutex_unlock(&g_state_lock);
            pthread_mutex_unlock(&g_cp_lock);
            break;
        }
        sleep_ms(RAW_RECONCILE_POLL_MS);
    }
    return NULL;
}

static void start_raw_reconcile_worker(void)
{
    pthread_mutex_lock(&g_state_lock);
    if (g_reconcile_running || (!g_precap_armed && !g_shutter_restore_pending) ||
        g_safe_stop || g_safety_locked) {
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    g_reconcile_running = 1;
    pthread_mutex_unlock(&g_state_lock);

    pthread_t tid;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_reconcile_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&tid, &attr, raw_reconcile_worker, NULL) != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_reconcile_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        log_event("WARN", "RAW_RECONCILE_SPAWN_FAIL", "failed to spawn raw_reconcile_worker");
    }
    (void)pthread_attr_destroy(&attr);
}

/* --- Menu callbacks --- */
/* Both input routes meet here so each checks the current arm state under the
 * same lock and uses the same shutter transaction and CP safety checks. */
static void apply_user_precap(int requested)
{
    struct stage4_config cfg_snap;
    char toast[160] = { 0 };
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    if (g_disable_requested) {
        g_menu_options[0].value = g_precap_armed && !g_precap_gate_lost;
        pthread_mutex_unlock(&g_state_lock);
        pthread_mutex_unlock(&g_cp_lock);
        return;
    }
    const int want_arm = requested < 0 ? !(g_precap_armed && !g_precap_gate_lost) : requested;
    const int dial = native_photo_dial(g_api, g_appfw_base);
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    const int save = apply_cp_precap_state(want_arm, 1, &cfg_snap, toast, sizeof(toast)) &&
        remember_manual_precap(dial, want_arm);

    pthread_mutex_lock(&g_state_lock);
    g_menu_options[0].value = g_precap_armed && !g_precap_gate_lost;
    pthread_mutex_unlock(&g_state_lock);
    pthread_mutex_unlock(&g_cp_lock);
    ui_toast(toast, 3500u);
    if (save)
        (void)save_memory_changes();
}

static void on_precap_toggle(PilotUiOption *opt, void *user)
{
    (void)user;
    if (opt)
        apply_user_precap(opt->value != 0);
}

static void *photo_key_worker(void *unused)
{
    (void)unused;
    apply_user_precap(-1);
    pthread_mutex_lock(&g_state_lock);
    g_photo_key_running = 0;
    pthread_mutex_unlock(&g_state_lock);
    return NULL;
}

/* Run firmware setting transactions from a worker, never the input queue. */
static int on_precap_photo_key(void)
{
    pthread_mutex_lock(&g_state_lock);
    if (g_safe_stop || g_disable_requested || !g_safety_ready || g_safety_locked || !g_uipc_v4_ok) {
        pthread_mutex_unlock(&g_state_lock);
        return 0;
    }
    if (g_photo_key_running) {
        pthread_mutex_unlock(&g_state_lock);
        return 1;
    }
    g_photo_key_running = 1;
    pthread_mutex_unlock(&g_state_lock);
#ifdef STAGE4_HOST_TEST
    (void)photo_key_worker(NULL);
#else
    pthread_t tid;
    if (pthread_create(&tid, NULL, photo_key_worker, NULL) != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_photo_key_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        return 0;
    }
    (void)pthread_detach(tid);
#endif
    return 1;
}

static PilotStatus assign_photo_key(int32_t index)
{
    static const uint32_t codes[PHOTO_KEY_COUNT] = {
        0, PILOT_UI_PHOTO_KEY_C1, PILOT_UI_PHOTO_KEY_C2, PILOT_UI_PHOTO_KEY_C3,
    };
#ifdef STAGE4_HOST_TEST
    extern PilotStatus host_test_assign_photo_key(uint32_t, PilotUiPhotoKeyFn);
    return host_test_assign_photo_key(codes[index], on_precap_photo_key);
#else
    PilotUiSetPhotoKeyFn assign = (PilotUiSetPhotoKeyFn)dlsym(RTLD_DEFAULT, PILOT_UI_SET_PHOTO_KEY_SYMBOL);
    return assign ? assign(codes[index], on_precap_photo_key) : PILOT_STATUS_UNSUPPORTED;
#endif
}

static PilotStatus set_photo_key_index(int32_t key)
{
    if (key < 0 || key >= PHOTO_KEY_COUNT)
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_state_lock);
    const int stopping = g_disable_requested;
    const int32_t previous = g_cfg.photo_key_idx;
    pthread_mutex_unlock(&g_state_lock);
    if (stopping)
        return PILOT_STATUS_CONFLICT;
    if (key == previous)
        return PILOT_STATUS_OK;
    const PilotStatus status = assign_photo_key(key);
    if (status != PILOT_STATUS_OK)
        return status;
    pthread_mutex_lock(&g_state_lock);
    struct stage4_config next = g_cfg;
    next.photo_key_idx = key;
    const int disabled = g_disable_requested;
    const int saved = !disabled && cfg_save_locked(g_api, &next);
    if (saved) {
        g_cfg = next;
    }
    pthread_mutex_unlock(&g_state_lock);
    if (saved)
        return PILOT_STATUS_OK;
    if (!disabled)
        (void)assign_photo_key(previous);
    return PILOT_STATUS_IO;
}

static int native_shortcut_assigned(uint32_t slot)
{
    pthread_mutex_lock(&g_state_lock);
    const int assigned = !g_disable_requested && (slot < PILOT_UI_NATIVE_FN_COUNT
        ? (g_cfg.fn_slots & (1u << slot)) != 0u
        : slot <= PILOT_UI_NATIVE_C3 && g_cfg.photo_key_idx == (int32_t)(slot - PILOT_UI_NATIVE_C1 + 1u));
    pthread_mutex_unlock(&g_state_lock);
    return assigned;
}

static PilotStatus assign_native_shortcut(uint32_t slot, int enabled)
{
    if (slot >= PILOT_UI_NATIVE_C1 && slot <= PILOT_UI_NATIVE_C3) {
        if (!enabled && !native_shortcut_assigned(slot))
            return PILOT_STATUS_OK;
        return set_photo_key_index(enabled ? (int32_t)(slot - PILOT_UI_NATIVE_C1 + 1u) : 0);
    }
    if (slot >= PILOT_UI_NATIVE_FN_COUNT)
        return PILOT_STATUS_INVALID_ARGUMENT;
    pthread_mutex_lock(&g_state_lock);
    if (g_disable_requested) {
        pthread_mutex_unlock(&g_state_lock);
        return PILOT_STATUS_CONFLICT;
    }
    struct stage4_config next = g_cfg;
    const uint32_t bit = 1u << slot;
    next.fn_slots = enabled ? next.fn_slots | bit : next.fn_slots & ~bit;
    const int saved = next.fn_slots == g_cfg.fn_slots || cfg_save_locked(g_api, &next);
    if (saved)
        g_cfg = next;
    pthread_mutex_unlock(&g_state_lock);
    return saved ? PILOT_STATUS_OK : PILOT_STATUS_IO;
}

#ifndef STAGE4_HOST_TEST
static int native_shortcut_armed(void)
{
    pthread_mutex_lock(&g_state_lock);
    const int armed = g_precap_armed && !g_precap_gate_lost;
    pthread_mutex_unlock(&g_state_lock);
    return armed;
}
#endif

static PilotStatus set_native_shortcut_callbacks(int enabled)
{
    static const PilotUiNativeShortcuts shortcuts = {
        native_shortcut_assigned, assign_native_shortcut, on_precap_photo_key,
    };
#ifdef STAGE4_HOST_TEST
    (void)enabled;
    (void)shortcuts;
    return PILOT_STATUS_OK;
#else
    PilotUiSetNativeShortcutsV2Fn set_v2 = (PilotUiSetNativeShortcutsV2Fn)dlsym(
        RTLD_DEFAULT, PILOT_UI_SET_NATIVE_SHORTCUTS_V2_SYMBOL);
    if (set_v2)
        return set_v2(enabled ? &shortcuts : NULL, native_shortcut_armed);
    PilotUiSetNativeShortcutsFn set = (PilotUiSetNativeShortcutsFn)dlsym(
        RTLD_DEFAULT, PILOT_UI_SET_NATIVE_SHORTCUTS_SYMBOL);
    return set ? set(enabled ? &shortcuts : NULL) : PILOT_STATUS_UNSUPPORTED;
#endif
}

#ifdef STAGE4_HOST_TEST
PilotStatus stage4_test_native_shortcut(uint32_t slot, int enabled)
{
    return assign_native_shortcut(slot, enabled);
}
#endif

#include "pilot_precapture_memory.inc"


static void apply_if_currently_armed(const char *fallback_toast)
{
    int armed;
    struct stage4_config cfg_snap;
    char toast[160] = { 0 };

    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    armed = g_precap_armed;
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    if (armed)
        (void)apply_cp_precap_state(1, 0, &cfg_snap, toast, sizeof(toast));
    pthread_mutex_unlock(&g_cp_lock);

    if (armed) {
        ui_toast(toast, 3000u);
    } else {
        ui_toast(fallback_toast, 2500u);
    }
}

static uint32_t precap_menu_choice_mask(size_t row)
{
    if (row != 1u && row != 3u)
        return UINT32_MAX;
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    struct stage4_config cfg = g_cfg;
    const PilotApi *api = g_api;
    const uintptr_t base = g_appfw_base;
    pthread_mutex_unlock(&g_state_lock);
    const struct precap_capacity p = precap_read_capacity(api, base);
    const uint32_t mask = row == 3u ? precap_capacity_reserves(p) :
        (precap_capacity_normalize(p, &cfg) ? precap_capacity_ranges(p, cfg.headroom_idx) : 0u);
    pthread_mutex_unlock(&g_cp_lock);
    return mask;
}

static void apply_capacity_option(int32_t choice, int is_reserve)
{
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    const PilotApi *api = g_api;
    const uintptr_t base = g_appfw_base;
    const int armed = g_precap_armed;
    struct stage4_config next = g_cfg;
    pthread_mutex_unlock(&g_state_lock);
    const struct precap_capacity p = precap_read_capacity(api, base);
    const uint32_t choices = is_reserve ? precap_capacity_reserves(p) :
        (precap_capacity_normalize(p, &next) ? precap_capacity_ranges(p, next.headroom_idx) : 0u);
    char toast[160] = { 0 };
    if (choices & (1u << choice)) {
        if (is_reserve)
            next.headroom_idx = headroom_cfg_idx_from_menu(choice);
        else
            apply_range_idx_to_cfg(choice, &next);
        uint32_t word = precap_capacity_normalize(p, &next);
        if (word && (!armed || apply_cp_precap_state(1, 0, &next, toast, sizeof(toast)))) {
            pthread_mutex_lock(&g_state_lock);
            if (armed) {
                /* The final arm check reads the active format again. Use that
                 * verified range even if it differs from the menu preview. */
                next = g_cfg;
                word = g_precap_capacity_word;
            } else {
                precap_commit_capacity_locked(api, &next);
            }
            pthread_mutex_unlock(&g_state_lock);
            const char *range = kRangeLogNames[range_idx_from_cfg(&next)];
            if (is_reserve)
                snprintf(toast, sizeof(toast), "RAW: %u slots / %s, max %uf",
                         (unsigned)kHeadroomSlots[next.headroom_idx], range, (unsigned)(word >> 16u));
            else
                snprintf(toast, sizeof(toast), "Range: %s / max %uf", range, (unsigned)(word >> 16u));
            log_event("INFO", "OPT_BUFFER_BUDGET", toast);
        }
    }
    pthread_mutex_lock(&g_state_lock);
    g_menu_options[1].value = range_idx_from_cfg(&g_cfg);
    g_menu_options[3].value = headroom_menu_idx_from_cfg(g_cfg.headroom_idx);
    pthread_mutex_unlock(&g_state_lock);
    pthread_mutex_unlock(&g_cp_lock);
    ui_toast(toast[0] ? toast : "PreCap: RAW buffer option unavailable", 2800u);
}

static void on_range_change(PilotUiOption *opt, void *user)
{
    (void)user;
    if (opt && opt->value >= 0 && opt->value < PRE_RANGE_COUNT)
        apply_capacity_option(opt->value, 0);
}

static void on_trigger_change(PilotUiOption *opt, void *user)
{
    (void)user;
    if (!opt || opt->value < 0 || opt->value >= TRIGGER_COUNT)
        return;
    const PilotApi *api;
    const struct precap_i18n *t = ui_str();
    char logmsg[128];
    char toast[128];

    pthread_mutex_lock(&g_state_lock);
    g_cfg.trigger_idx = opt->value;
    api = g_api;
    cfg_save_locked(api, &g_cfg);
    pthread_mutex_unlock(&g_state_lock);

    snprintf(logmsg, sizeof(logmsg), "PreCap Trig -> %s", kTriggerChoices[opt->value]);
    log_event("INFO", "OPT_TRIG", logmsg);
    snprintf(toast, sizeof(toast), t->toast_trig_fmt, t->trigger_choices[opt->value]);
    apply_if_currently_armed(toast);
}

static void on_headroom_change(PilotUiOption *opt, void *user)
{
    (void)user;
    if (opt && opt->value >= 0 && opt->value < HEADROOM_COUNT)
        apply_capacity_option(opt->value, 1);
}

/* --- Runtime read-only collector toggle (0 writes, reset to OFF on boot) --- */
static void on_collect_toggle(PilotUiOption *opt, void *user)
{
    (void)user;
    if (!opt)
        return;
    const PilotApi *api;
    const struct precap_i18n *t = ui_str();
    int safe_stop, locked, ready, running;
    int want_on = (opt->value != 0) ? 1 : 0;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    safe_stop = g_safe_stop || g_disable_requested;
    locked = g_safety_locked;
    ready = g_safety_ready;
    running = g_collect_running;
    pthread_mutex_unlock(&g_state_lock);

    if (want_on) {
        if (safe_stop || locked || !ready || running ||
            !api || !api->cp_mem || !api->cp_mem->read) {
            opt->value = running ? 1 : 0;
            if (safe_stop) ui_toast(t->toast_safe_stop_active, 3000u);
            else if (locked) ui_toast(t->toast_safety_lock_arm, 3000u);
            else if (!ready) ui_toast(t->toast_collect_init, 2500u);
            else if (running) ui_toast(t->toast_collect_already, 2500u);
            else ui_toast(t->toast_collect_no_read, 3000u);
            log_event("WARN", "COLLECT_REFUSED", "toggle ON refused by safety gate");
            return;
        }
        pthread_mutex_lock(&g_state_lock);
        g_collect_on = 1;
        g_collect_stop_req = 0;
        g_collect_running = 1;
        struct stage4_config cfg_snap = g_cfg;
        int armed_now = g_precap_armed;
        pthread_mutex_unlock(&g_state_lock);
#ifndef STAGE4_HOST_TEST
        {
            pthread_t tid;
            pthread_attr_t attr;
            if (pthread_attr_init(&attr) != 0) {
                pthread_mutex_lock(&g_state_lock);
                g_collect_on = 0;
                g_collect_running = 0;
                opt->value = 0;
                pthread_mutex_unlock(&g_state_lock);
                log_event("ERROR", "COLLECT_THREAD_FAIL", "pthread_attr_init failed");
                ui_toast(t->toast_collect_thread_fail, 3000u);
                return;
            }
            (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            int trc = pthread_create(&tid, &attr, collect_worker, NULL);
            (void)pthread_attr_destroy(&attr);
            if (trc != 0) {
                pthread_mutex_lock(&g_state_lock);
                g_collect_on = 0;
                g_collect_running = 0;
                opt->value = 0;
                pthread_mutex_unlock(&g_state_lock);
                log_event("ERROR", "COLLECT_THREAD_FAIL", "failed to spawn collect_worker");
                ui_toast(t->toast_collect_thread_fail, 3000u);
                return;
            }
        }
#endif
        {
            char cdet[224];
            snprintf(cdet, sizeof(cdet),
                     "session start: mode=%s time=%s trig=%s headroom=%u armed=%d",
                     kLimitModeChoices[cfg_snap.limit_mode_idx],
                     kPreTimeChoices[cfg_snap.pre_time_idx],
                     kTriggerChoices[cfg_snap.trigger_idx],
                     (unsigned)kHeadroomSlots[cfg_snap.headroom_idx],
                     armed_now);
            log_event("INFO", "COLLECT_ON", cdet);
        }
        ui_toast(t->toast_collect_on, 3000u);
    } else {
        int was_running;
        pthread_mutex_lock(&g_state_lock);
        g_collect_on = 0;
        g_collect_stop_req = 1;
        was_running = g_collect_running;
        pthread_mutex_unlock(&g_state_lock);
        log_event("INFO", "COLLECT_OFF", "stop requested (worker flushes summary)");
        ui_toast(was_running ? t->toast_collect_off : t->toast_collect_off_idle, 2500u);
    }
}

static int shutter_read_enum(const PilotApi *api, uintptr_t base, uintptr_t off)
{
    uint8_t value[4];
    if (!api || !api->memory_read || !base ||
        api->memory_read(base + off, value, sizeof(value)) != PILOT_STATUS_OK)
        return -1;
    const uint32_t type = rd_u32_le(value, 0);
    return type <= SHUTTER_ELECTRONIC ? (int)type : -1;
}

static int shutter_set_type(const PilotApi *api, uintptr_t base, uint32_t type)
{
    if (shutter_read_enum(api, base, g_shutter_set_off) == (int)type &&
        shutter_read_enum(api, base, g_shutter_act_off) == (int)type)
        return 1;

#ifdef STAGE4_HOST_TEST
    extern int host_test_shutter_request(uint32_t type);
    if (!host_test_shutter_request(type))
        return 0;
#else
    static const uint32_t init_signature[] = {
        0xf0030021u, 0x913d6021u, 0xf9000001u, 0xd65f03c0u,
    };
    static const uint32_t set_signature[] = {
        0xa9ba7bfdu, 0xd2800022u, 0x910003fdu, 0xf90013f5u,
    };
    uint32_t code[4], sequence;
    if (!api || !api->memory_read || !base ||
        api->memory_read(base + APPFW_SHUTTER_MODEL_INIT, code, sizeof(code)) != PILOT_STATUS_OK ||
        memcmp(code, init_signature, sizeof(code)) != 0 ||
        api->memory_read(base + APPFW_SHUTTER_MODEL_SET, code, sizeof(code)) != PILOT_STATUS_OK ||
        memcmp(code, set_signature, sizeof(code)) != 0 ||
        api->memory_read(base + APPFW_SHUTTER_MODEL_SET + 0x38u, &sequence, sizeof(sequence)) !=
            PILOT_STATUS_OK || sequence != 0x5283e300u) { /* 0x1F18 still-shutter transaction */
        log_event("WARN", "SHUTTER_SET_UNAVAILABLE", "native model signature mismatch");
        return 0;
    }
    uintptr_t model = 0;
    void (*init_model)(uintptr_t *) = (void (*)(uintptr_t *))(base + APPFW_SHUTTER_MODEL_INIT);
    void (*set_type)(uintptr_t *, uint32_t) =
        (void (*)(uintptr_t *, uint32_t))(base + APPFW_SHUTTER_MODEL_SET);
    init_model(&model);
    set_type(&model, type);
#endif

    int selected = -1, actual = -1;
    for (unsigned i = 0; i < 12u; ++i) {
        selected = shutter_read_enum(api, base, g_shutter_set_off);
        actual = shutter_read_enum(api, base, g_shutter_act_off);
        if (selected == (int)type && actual == (int)type) {
            log_event("INFO", "SHUTTER_TYPE_CONFIRMED",
                      type == SHUTTER_ELECTRONIC ? "electronic" : "mechanical");
            return 1;
        }
        sleep_ms(25u);
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "request=%u set=%d act=%d", (unsigned)type, selected, actual);
    log_event("WARN", "SHUTTER_SWITCH_FAILED", msg);
    return 0;
}

/* Called with g_cp_lock held after admission to pre-capture has stopped. */
static int shutter_restore_when_idle(const PilotApi *api, uintptr_t base)
{
    const int dial = native_photo_dial(api, base);
    if (dial < 0)
        return 0;
    if (dial != g_shutter_owned_dial) {
        /* The newly recalled mode owns its shutter selection. */
        g_shutter_restore_pending = 0;
        g_shutter_owned_dial = -1;
        return 1;
    }
    uint8_t ctrl[48], pool[56];
    if (g_fix.pending || g_fix.deferred ||
        !ap_check_write_idle(api, base, NULL, NULL) ||
        api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl)) != PILOT_STATUS_OK ||
        api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool)) != PILOT_STATUS_OK ||
        rd_u32_le(ctrl, 0x1Cu) || rd_u32_le(ctrl, 0x0Cu) || rd_u32_le(pool, 0x2Cu))
        return 0;
    if (!shutter_set_type(api, base, SHUTTER_MECHANICAL))
        return -1;
    g_shutter_restore_pending = 0;
    g_shutter_owned_dial = -1;
    return 1;
}

#ifdef STAGE4_HOST_TEST
/* --- Playback-block report (read only; retained for host regression tests) --- */
static void on_fix_play_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    const PilotApi *api;
    uintptr_t base;
    int ready, locked;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    base = g_appfw_base;
    ready = g_safety_ready;
    locked = g_safety_locked;
    pthread_mutex_unlock(&g_state_lock);

    if (!api || !api->memory_read || !api->memory_patch || base == 0u || locked || !ready) {
        ui_toast("PlayFix: module not ready", 4000u);
        log_event("WARN", "PLAY_FIX_REFUSED", "module not ready or memory_patch unavailable");
        return;
    }

    /* Clear ONLY the derived per-function inhibit byte that the PLAY handler
     * reads as its 7th input.
     *
     * Why only this byte: clearing the 0x011C transaction state (v4.2.16..22)
     * forged "registration finished" while the AP content database still held a
     * half-finished transaction, and the camera hung on entering playback. This
     * byte is a derived cache, not the transaction: leaving 0x011C truthful
     * means the worst case is the old clean refusal, not a hang.
     */
    uint8_t inh = 0;
    if (api->memory_read(base + g_play_gate_off[GATE_INH_START_PLAY], &inh, 1u) != PILOT_STATUS_OK) {
        ui_toast("PlayFix: cannot read block byte", 4000u);
        log_event("WARN", "PLAY_FIX_REFUSED", "inhibit byte unreadable");
        return;
    }

    uint32_t blocking = 0;
    for (size_t i = 0; i < PLAY_GATE_COUNT; ++i) {
        uint8_t v[4] = { 0 };
        if (api->memory_read(base + g_play_gate_off[i], v, kPlayGate[i].size) == PILOT_STATUS_OK &&
            play_gate_blocks(i, v))
            blocking |= 1u << i;
    }

    char names[220];
    describe_blocking(blocking, names, sizeof(names));

    if (inh == 0u) {
        char line[384];
        snprintf(line, sizeof(line),
                 "inhibit byte already 0; blocking=0x%02x [%s] (registration left untouched)",
                 (unsigned)blocking, names);
        log_event("INFO", "PLAY_FIX_NOOP", line);
        trace_emit(api, line);
        ui_toast(blocking ? "PlayGate: other gates still set" : "PlayGate: nothing blocks", 4500u);
        return;
    }

    /* DISABLED. On 2026-11-29 clearing this single derived byte -- with 0x011C
     * left truthful at 1 -- still hung the camera the moment PLAY was pressed.
     * The log showed all seven gates reading "not blocking" right before it:
     *
     *   PLAY_FIX_AFTER: cleared inhibit byte rc=0 inh=0 blocking: 0x40->0x00
     *                   [none] (0x011C left untouched: reg_set=1)
     *
     * So this byte is not a redundant blocker to be removed; it is a load-bearing
     * interlock. While the content-registration transaction is unfinished it must
     * read 1, and forcing it to 0 lets playback run into a state the firmware
     * cannot service. That closes the memory-write avenue completely: no amount
     * of writing AP state can restore playback, because the missing piece is
     * work, not a flag. The only correct fix is to complete the registration
     * finish, which belongs to the CP->AP count notification path.
     */
    const PilotStatus rc = PILOT_STATUS_UNSUPPORTED;

    uint8_t after = 0xFFu;
    (void)api->memory_read(base + g_play_gate_off[GATE_INH_START_PLAY], &after, 1u);

    uint32_t blocking_after = 0;
    for (size_t i = 0; i < PLAY_GATE_COUNT; ++i) {
        uint8_t v[4] = { 0 };
        if (api->memory_read(base + g_play_gate_off[i], v, kPlayGate[i].size) == PILOT_STATUS_OK &&
            play_gate_blocks(i, v))
            blocking_after |= 1u << i;
    }
    char names_after[220];
    describe_blocking(blocking_after, names_after, sizeof(names_after));

    uint8_t regv[4] = { 0 };
    (void)api->memory_read(base + g_reg_set_off, regv, sizeof(regv));
    char line[448];
    snprintf(line, sizeof(line),
             "WRITE DISABLED (freezes: interlock is load-bearing) rc=%d inh=%u blocking: 0x%02x->0x%02x [%s] "
             "(0x011C left untouched: reg_set=%u)",
             (int)rc, (unsigned)after,
             (unsigned)blocking, (unsigned)blocking_after, names_after,
             (unsigned)rd_u32_le(regv, 0u));
    log_event(rc == PILOT_STATUS_OK ? "INFO" : "WARN", "PLAY_FIX_AFTER", line);
    trace_emit(api, line);

    if (rc != PILOT_STATUS_OK)
        ui_toast("PlayGate: blocked - needs reboot", 5000u);
    else if (after != 0u)
        ui_toast("PlayGate: blocked (interlock holding)", 4500u);
    else if (blocking_after == 0u)
        ui_toast("PlayGate: reported", 4000u);
    else
        ui_toast("PlayGate: other gates set", 4500u);
}
static void on_unhook_cp_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    char toast[160];
    (void)unhook_cp_ram_to_stock(toast, sizeof(toast));
    ui_toast(toast, 4000u);
}
#endif /* STAGE4_HOST_TEST */

static PilotUiOption g_menu_options[MENU_OPT_COUNT] = {
    { "Pre-Capture",     PILOT_UI_OPT_BOOL, 0, NULL,                         0,               NULL, on_precap_toggle,  NULL },
    { "Range", PILOT_UI_OPT_ENUM, 0, kI18n[0].range_choices,       PRE_RANGE_COUNT, NULL, on_range_change,   NULL },
    { "Trigger",   PILOT_UI_OPT_ENUM, 0, kI18n[0].trigger_choices,     TRIGGER_COUNT,   NULL, on_trigger_change, NULL },
    { "RAW Reserve",    PILOT_UI_OPT_ENUM, 1, kI18n[0].headroom_choices,    HEADROOM_COUNT,  NULL, on_headroom_change,NULL },
    { "Trace",    PILOT_UI_OPT_BOOL, 0, NULL,                         0,               NULL, on_collect_toggle, NULL },
};

static void *startup_worker(void *unused)
{
    (void)unused;
    const PilotApi *api;

    pthread_mutex_lock(&g_state_lock);
    api = g_disable_requested ? NULL : g_api;
    pthread_mutex_unlock(&g_state_lock);
    if (!api)
        return NULL;

    char ks[16] = {0};
    const PilotStatus stop = api->file && api->file->read
        ? api->file->read(api->file, KILL_SWITCH_FILE, ks, sizeof(ks) - 1u)
        : PILOT_STATUS_UNSUPPORTED;
    if (stop != PILOT_STATUS_NOT_FOUND) {
        pthread_mutex_lock(&g_state_lock);
        g_safe_stop = 1;
        g_safety_locked = 1;
        pthread_mutex_unlock(&g_state_lock);
        log_event("WARN", "SAFE_STOP_ACTIVE", stop == PILOT_STATUS_OK
                  ? "SAFE_STOP file present; module dormant (0 CP writes)"
                  : "SAFE_STOP check indeterminate; module dormant (0 CP writes)");
        ui_toast(ui_str()->toast_safe_stop_dormant, 3500u);
        return NULL;
    }

    run_startup_selftest(api);

    /* Environment first, in the same file the operator will send. */
    trace_boot_banner(api);
#ifndef STAGE4_HOST_TEST
    sleep_ms(2500u);
    monitor_memory_modes(api);
#endif

    return NULL;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!api || api->abi_version != PILOT_ABI_VERSION || api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_UNSUPPORTED;

    pthread_mutex_lock(&g_state_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_state_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    g_started = 1;
    g_safe_stop = 0;
    g_disable_requested = 0;
    g_safety_ready = 0;
    g_safety_locked = 0;
    g_uipc_v4_ok = 0;
    g_hooks_installed = 0;
    g_precap_armed = 0;
    g_shutter_restore_pending = 0;
    g_shutter_owned_dial = -1;
    g_collect_on = 0;
    g_collect_running = 0;
    g_collect_stop_req = 0;
    g_reconcile_running = 0;
    g_reconcile_idle_ticks = 0u;
    g_reconcile_last_u = 0u;
    g_raw_freed_ok = 0;
    g_ui_registered = 0;
    g_hook_mask = 0;
    g_err_count = 0;
    g_precap_gate_lost = 0;
    g_precap_gate_recovered = 0;
    g_precap_cp_restart_pending = 0;
    g_precap_capacity_word = 0;
    memset(g_precap_fps, 0, sizeof(g_precap_fps));
    memset(g_last_gf, 0, sizeof(g_last_gf));
    pthread_mutex_unlock(&g_state_lock);

    start_event_log(api);
    if (!start_trace_file(api, "=== A6700 PreCap startup trace ===\n", 0))
        log_event("WARN", "TRACE_LOG_UNAVAILABLE", "trace could not be opened; using the event log");

    if (api->log && api->log->print)
        (void)api->log->print("PRECAP_STAGE4_INIT " STAGE4_VERSION " boot_armed=0");

    {
        char env[160];
        snprintf(env, sizeof(env), "pilot_ver=%s abi=%u flags=0x%08x hooks_blob=%uB",
                 api->version_string ? api->version_string : "null",
                 (unsigned)api->abi_version,
                 (unsigned)api->feature_flags,
                 (unsigned)CP_HOOKS_CODE_SIZE);
        log_event("INFO", "INIT", env);
    }

    cfg_load_or_default(api);

    pthread_mutex_lock(&g_state_lock);
    g_memory_normal_armed = g_cfg.normal_armed;
    char recall_info[96];
    snprintf(recall_info, sizeof(recall_info), "normal=%d mr_saved=0x%x mr_on=0x%x; waits for verified idle view",
             g_memory_normal_armed, (unsigned)g_cfg.memory_saved, (unsigned)g_cfg.memory_armed);
    g_menu_options[0].value = 0; /* Boot-default OFF */
    g_menu_options[1].value = range_idx_from_cfg(&g_cfg);
    g_menu_options[2].value = g_cfg.trigger_idx;
    g_menu_options[3].value = headroom_menu_idx_from_cfg(g_cfg.headroom_idx);
    g_menu_options[4].value = 0; /* Collect Mode boot-default OFF */
    const int32_t photo_key = g_cfg.photo_key_idx;
    pthread_mutex_unlock(&g_state_lock);
    log_event("INFO", "PRECAP_BOOT_RECALL", recall_info);

    apply_ui_language(camera_ui_language());

    PilotStatus ui_rc = ui_register(MODULE_UI_NAME, g_menu_options, MENU_OPT_COUNT);
    if (ui_rc == PILOT_STATUS_OK) {
        pthread_mutex_lock(&g_state_lock);
        g_ui_registered = 1;
        pthread_mutex_unlock(&g_state_lock);
#ifndef STAGE4_HOST_TEST
        PilotUiRegisterChoiceMaskFn register_mask = (PilotUiRegisterChoiceMaskFn)dlsym(
            RTLD_DEFAULT, PILOT_UI_REGISTER_CHOICE_MASK);
        if (register_mask)
            (void)register_mask(MODULE_UI_NAME, precap_menu_choice_mask);
#endif
        ui_register_option_help(MODULE_UI_NAME, g_menu_helps, MENU_OPT_COUNT);
        ui_register_lang_cb(MODULE_UI_NAME, on_ui_lang_change, NULL);
        char message[96];
        snprintf(message, sizeof(message), "%u options + guides registered with pilot_menu_ui.so",
                 (unsigned)MENU_OPT_COUNT);
        log_event("INFO", "UI_REGISTERED", message);
        if (photo_key != 0 && assign_photo_key(photo_key) != PILOT_STATUS_OK)
            log_event("WARN", "PHOTO_KEY_UNAVAILABLE", "saved shortcut could not be applied");
        register_memory_save_callback();
        if (set_native_shortcut_callbacks(1) != PILOT_STATUS_OK)
            log_event("WARN", "NATIVE_SHORTCUTS_UNAVAILABLE", "native key and Fn chooser hooks unavailable");
#ifndef STAGE4_HOST_TEST
        const PilotUiSetPrecaptureStatusFn show = (PilotUiSetPrecaptureStatusFn)dlsym(
            RTLD_DEFAULT, PILOT_UI_SET_PRECAPTURE_STATUS_SYMBOL);
        if (show)
            (void)show(PILOT_PRECAPTURE_HIDDEN);
#endif
    } else {
        char umsg[96];
        snprintf(umsg, sizeof(umsg), "pilot_menu_ui absent/unavailable rc=%d (degraded OK)", (int)ui_rc);
        log_event("WARN", "UI_NOT_LOADED", umsg);
    }

#ifdef STAGE4_HOST_TEST
    (void)startup_worker(NULL);
    return PILOT_STATUS_OK;
#else
    pthread_t tid;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return PILOT_STATUS_SYSTEM;
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, startup_worker, NULL);
    (void)pthread_attr_destroy(&attr);
    if (rc != 0) {
        log_event("ERROR", "INIT_THREAD_FAIL", "failed to spawn startup_worker");
        return PILOT_STATUS_SYSTEM;
    }
    return PILOT_STATUS_OK;
#endif
}

#ifdef STAGE4_HOST_TEST
void stage4_test_reset(void)
{
    pthread_mutex_lock(&g_state_lock);
    g_api = NULL;
    g_started = 0;
    g_safe_stop = 0;
    g_disable_requested = 0;
    reset_memory_modes_for_test();
    g_safety_ready = 0;
    g_safety_locked = 0;
    g_uipc_v4_ok = 0;
    g_hooks_installed = 0;
    g_precap_armed = 0;
    g_shutter_restore_pending = 0;
    g_shutter_owned_dial = -1;
    g_collect_on = 0;
    g_collect_running = 0;
    g_collect_stop_req = 0;
    g_reconcile_running = 0;
    g_reconcile_idle_ticks = 0u;
    g_reconcile_last_u = 0u;
    g_raw_freed_ok = 0;
    g_ui_registered = 0;
    g_appfw_base = 0;
    g_ap_matched = 0;
    g_cp_matched = 0;
    g_hook_mask = 0;
    g_log_lines = 0;
    g_err_count = 0;
    g_precap_gate_lost = 0;
    g_precap_gate_recovered = 0;
    g_precap_cp_restart_pending = 0;
    g_precap_capacity_word = 0;
    memset(g_precap_fps, 0, sizeof(g_precap_fps));
    memset(g_last_gf, 0, sizeof(g_last_gf));
    cfg_set_defaults(&g_cfg);
    init_play_field_offsets();
    g_menu_options[0].value = 0;
    g_menu_options[1].value = range_idx_from_cfg(&g_cfg);
    g_menu_options[2].value = g_cfg.trigger_idx;
    g_menu_options[3].value = headroom_menu_idx_from_cfg(g_cfg.headroom_idx);
    g_menu_options[4].value = 0;
    g_photo_key_running = 0;
    g_ui_lang = PILOT_UI_LANG_EN;
    pthread_mutex_unlock(&g_state_lock);
    /* Keep the worker entry points referenced in host builds. */
    (void)collect_worker;
    (void)raw_reconcile_worker;
    (void)start_raw_reconcile_worker;
}
int stage4_test_reconcile_step(void) { return raw_reconcile_step(g_api); }
uintptr_t stage4_test_wbuf_off(int slot) { return slot == 0 ? g_wbuf_s1_off : g_wbuf_s2_off; }
uintptr_t stage4_test_raw_freed_off(void) { return g_raw_freed_off; }
uintptr_t stage4_test_lang_off(void) { return g_lang_off; }
int stage4_test_get_lang(void) { return g_ui_lang; }
void stage4_test_notify_lang(int lang) { on_ui_lang_change(lang, NULL); }
const PilotUiOptionHelp *stage4_test_get_option_helps(size_t *n)
{
    if (n)
        *n = MENU_OPT_COUNT;
    return g_menu_helps;
}
void stage4_test_set_headroom(int32_t cfg_idx)
{
    g_menu_options[3].value = headroom_menu_idx_from_cfg(cfg_idx);
    g_menu_options[3].on_change(&g_menu_options[3], NULL);
}
void stage4_test_unhook_cp(void)
{
    PilotUiOption tmp = { "Unhook CP RAM", PILOT_UI_OPT_ACTION, 0, NULL, 0, "Restore", on_unhook_cp_action, NULL };
    on_unhook_cp_action(&tmp, NULL);
}
void stage4_test_report_play_block(void)
{
    PilotUiOption tmp = { "Report PLAY Block", PILOT_UI_OPT_ACTION, 0, NULL, 0, "Report", on_fix_play_action, NULL };
    on_fix_play_action(&tmp, NULL);
}
int stage4_test_collect_toggle(int on)
{
    g_menu_options[4].value = on ? 1 : 0;
    g_menu_options[4].on_change(&g_menu_options[4], NULL);
    return g_menu_options[4].value;
}
int stage4_test_is_ready(void) { return g_safety_ready; }
int stage4_test_is_locked(void) { return g_safety_locked; }
int stage4_test_is_uipc_ok(void) { return g_uipc_v4_ok; }
int stage4_test_is_armed(void) { return g_precap_armed; }
int stage4_test_hooks_installed(void) { return g_hooks_installed; }
uint32_t stage4_test_hook_mask(void) { return g_hook_mask; }
PilotUiOption *stage4_test_get_options(size_t *n) { if (n) *n = MENU_OPT_COUNT; return g_menu_options; }
uint32_t stage4_test_choice_mask(size_t row) { return precap_menu_choice_mask(row); }

/* Expose the resolved PLAY-gate inputs so host tests can pin them. */
size_t stage4_test_play_field_count(void) { return PLAY_GATE_COUNT; }
uintptr_t stage4_test_play_field_off(size_t i)
{
    return i <= PLAY_GATE_COUNT ? g_play_gate_off[i] : 0u;
}
uintptr_t stage4_test_play_field_literal(size_t i)
{
    return i <= PLAY_GATE_COUNT ? kPlayGate[i].fallback : 0u;
}
uintptr_t stage4_test_prop_getter(size_t i)
{
    return i <= PLAY_GATE_COUNT ? kPlayGate[i].accessor : 0u;
}

/* Logging hooks: drive the real sinks from the host tests. */
void stage4_test_emit_warn(const char *tag, const char *msg)
{
    log_event("WARN", tag, msg);
}
void stage4_test_trace_line(const char *line)
{
    const PilotApi *api = g_api;
    if (api)
        trace_emit(api, line);
}
void stage4_test_trace_flush(void)
{
    trace_flush_repeat(g_api);
}
unsigned host_test_trace_bytes(void) { return (unsigned)g_trace_bytes; }
/* Reset the trace sink between host tests: the byte budget is a one-way latch on
 * device, so without this every test after the cap test sees a silent file. */
void host_test_trace_reset(void)
{
    pthread_mutex_lock(&g_trace_lock);
    g_trace_seq = 0u;
    g_trace_bytes = 0u;
    g_trace_capped = 0;
    g_trace_dup_hash = 0u;
    g_trace_dup_len = 0u;
    g_trace_dup_count = 0u;
    pthread_mutex_unlock(&g_trace_lock);
}


/* Drive one bounded collect session synchronously (deterministic host test). */
void stage4_test_collect_run(int max_samples)
{
    const PilotApi *api = g_api;
    if (!api)
        return;
    pthread_mutex_lock(&g_state_lock);
    g_collect_on = 1;
    g_collect_stop_req = 0;
    g_collect_running = 1;
    pthread_mutex_unlock(&g_state_lock);
    collect_run_session(api, (uint32_t)max_samples);
    pthread_mutex_lock(&g_state_lock);
    g_collect_running = 0;
    pthread_mutex_unlock(&g_state_lock);
}

#endif

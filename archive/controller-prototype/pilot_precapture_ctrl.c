/*
 * Sony ILCE-6700 (Ver.2.00) Pre-Capture Stage-2 Controller & Safety Guard
 *
 * SAFETY CONTRACT (Stage 2):
 *   - 0 flash writes; 0 AP firmware writes; 0 CP RAM writes.
 *     (NEVER invokes memory_patch, cp_mem->write, or cp_mem->patch.)
 *   - Fail-closed anchor verification: all 9 AP anchors and 5 CP core anchors
 *     must match Sony ILCE-6700 Ver.2.00 byte-for-byte before enabling actions.
 *   - Kill-switch support: placing a file named "SAFE_STOP" inside
 *     /pilot/modules/pilot_precapture_ctrl/ (or /pilot/disable) halts all work.
 *   - Graceful UI degradation: works with or without pilot_menu_ui.so.
 *   - Bounded structured logging to module.log, stage2_log.txt, and
 *     diag_report.txt with consecutive-error circuit breaker.
 */

#define _GNU_SOURCE
#include "../../include/pilot.h"
#include "../../include/pilot_ui.h"

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define STAGE2_VERSION        "stage2-ctrl-v2.0.0"
#define MODULE_UI_NAME        "pilot_precapture_ctrl.so"
#define CONFIG_FILE_NAME      "config.json"
#define LOG_FILE_NAME         "stage2_log.txt"
#define DIAG_FILE_NAME        "diag_report.txt"
#define KILL_SWITCH_FILE      "SAFE_STOP"

#define MAX_LOG_LINES         800u
#define DIAG_SAMPLE_COUNT     225u   /* 225 * 200ms = 45 seconds */
#define DIAG_SAMPLE_MS        200u
#define DIAG_MAX_CONSEC_ERR   10u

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
};

/* AP .bss model offsets */
#define AP_BSS_TIME_SHIFT      0x08D37250u
#define AP_BSS_PRE_SECONDS     0x08D37260u
#define AP_BSS_START_TRIGGER   0x08D37284u
#define AP_BSS_PROHIBITED      0x08D9BCF0u

/* --- A6700 Ver.2.00 CP anchors (absolute CP VA) --- */
struct cp_anchor {
    const char *name;
    uint64_t va;
    uint8_t stock[8];
};

static const struct cp_anchor kCpCoreAnchors[] = {
    { "pid_4172",      0x008BF4B0ull, { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 } },
    { "pid_4173",      0x008BF4B4ull, { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf } },
    { "ts_dispatch",   0x0046E808ull, { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 } },
    { "kind2_prod",    0x0046A0EEull, { 0x95,0xf8,0x37,0x0d,0x00,0x28,0x46,0xf2 } },
    { "prune_hook",    0x00AF5968ull, { 0x79,0xf5,0xe8,0xb0,0xf0,0xb5,0x03,0xaf } },
};

/* Live CP telemetry addresses (all read-only) */
#define CP_VA_READY_PROBE      0x0199ECBCull /* 16B */
#define CP_VA_CTX_RAW_HDR      0x01684340ull /* 16B: +0 id, +8 mode_idx */
#define CP_VA_CTX_CAP_MODE     0x016844A0ull /* 4B:  ctx_raw[0x160] checked by fn_b1b378 */
#define CP_VA_CTX_D30          0x01685078ull /* 16B: ctx[0xD37] at +7 (0x0168507F) */
#define CP_VA_RAW_POOL_FULL    0x0198AE7Cull /* 56B: +0x1C alloc, +0x20 ch2, +0x24 lim, +0x2C refcnt */
#define CP_VA_G_F0             0x0199EF90ull /* 4B:  G+0xF0..0xF3 */
#define CP_VA_CTRL             0x0199176Cull /* 48B: TimeshiftQueueController */
#define CP_VA_TS_STATE         0x019917A4ull /* 12B: count, enable, frc */

/* Read-only data cave scan range: 0x011F0000..0x01218000 (40 blocks * 4KB = 160KB) */
#define CP_DATA_SCAN_BASE      0x011F0000ull
#define CP_DATA_SCAN_BLOCKS    40u
#define CP_DATA_SCAN_BLOCK_SZ  4096u

/* --- Persistent user configuration (Stage-2 SD card only) --- */
enum {
    PRE_TIME_COUNT = 6,
    TRIGGER_COUNT  = 3,
    LIMIT_MODE_COUNT = 2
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
    "Time (ms)", "Count(Safe 5f)"
};

struct stage2_config {
    int32_t pre_time_idx;   /* default 3 = 0.5s */
    int32_t trigger_idx;    /* default 0 = S1 */
    int32_t limit_mode_idx; /* default 0 = Time */
};

/* --- Module state (guarded by g_state_lock) --- */
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
static const PilotApi *g_api = NULL;
static int g_started = 0;
static int g_safe_stop = 0;
static int g_safety_ready = 0;
static int g_safety_locked = 0;
static int g_diag_running = 0;
static int g_ui_registered = 0;
static uintptr_t g_appfw_base = 0;
static uint32_t g_ap_matched = 0;
static uint32_t g_cp_matched = 0;
static uint32_t g_log_lines = 0;
static uint32_t g_err_count = 0;
static struct stage2_config g_cfg = { 3, 0, 0 };

/* --- Optional host-test hooks --- */
#ifdef STAGE2_HOST_TEST
extern uintptr_t host_test_find_appfw_base(void);
extern PilotStatus host_test_ui_show_text(const char *text, uint32_t duration_ms);
extern PilotStatus host_test_ui_register_options(const char *module_name,
                                                 PilotUiOption *options,
                                                 size_t option_count);
#endif

static uint32_t rd_u32_le(const uint8_t *b, size_t off)
{
    return (uint32_t)b[off] |
           ((uint32_t)b[off + 1u] << 8) |
           ((uint32_t)b[off + 2u] << 16) |
           ((uint32_t)b[off + 3u] << 24);
}

static void sleep_ms(uint32_t ms)
{
#ifdef STAGE2_HOST_TEST
    (void)ms;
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
#ifdef STAGE2_HOST_TEST
    (void)host_test_ui_show_text(msg, ms);
#else
    (void)pilot_ui_show_text(msg, ms);
#endif
}

static PilotStatus ui_register(const char *name, PilotUiOption *opts, size_t count)
{
#ifdef STAGE2_HOST_TEST
    return host_test_ui_register_options(name, opts, count);
#else
    return pilot_ui_register_options(name, opts, count);
#endif
}

static void log_event(const char *level, const char *tag, const char *detail)
{
    const PilotApi *api;
    uint32_t line_no;
    char utc[40];
    char line[384];
    char with_nl[400];

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    if (!api) {
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    if (g_log_lines >= MAX_LOG_LINES) {
        pthread_mutex_unlock(&g_state_lock);
        return;
    }
    line_no = ++g_log_lines;
    pthread_mutex_unlock(&g_state_lock);

    utc[0] = '\0';
    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    snprintf(line, sizeof(line), "[%s][%s][#%u] %s: %s",
             utc[0] ? utc : "no-utc",
             level ? level : "INFO",
             (unsigned)line_no,
             tag ? tag : "EVENT",
             detail ? detail : "");

    if (api->mlog && api->mlog->print)
        (void)api->mlog->print(api->mlog, line);

    if (api->file && api->file->append) {
        int n = snprintf(with_nl, sizeof(with_nl), "%s\n", line);
        if (n > 0)
            (void)api->file->append(api->file, LOG_FILE_NAME, with_nl);
    }
}

static void diag_emit(const PilotApi *api, const char *line)
{
    char with_nl[512];
    if (!api || !line)
        return;
    if (api->mlog && api->mlog->print)
        (void)api->mlog->print(api->mlog, line);
    if (api->file && api->file->append) {
        int n = snprintf(with_nl, sizeof(with_nl), "%s\n", line);
        if (n > 0)
            (void)api->file->append(api->file, DIAG_FILE_NAME, with_nl);
    }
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

/* --- Config load/save with strict validation & safe default fallback --- */
static void cfg_set_defaults(struct stage2_config *c)
{
    c->pre_time_idx = 3;   /* 0.5s */
    c->trigger_idx = 0;    /* Half-Press (S1) */
    c->limit_mode_idx = 0; /* Time (ms) */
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
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')
        ++p;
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
    if (digits == 0 || digits > 9)
        return 0;
    *out = (int32_t)(neg ? -val : val);
    return 1;
}

static void cfg_save_locked(const PilotApi *api, const struct stage2_config *c)
{
    char buf[256];
    PilotStatus rc;
    if (!api || !api->file || !api->file->write)
        return;
    snprintf(buf, sizeof(buf),
             "{\n"
             "  \"schema\": 2,\n"
             "  \"pre_time_idx\": %d,\n"
             "  \"trigger_idx\": %d,\n"
             "  \"limit_mode_idx\": %d\n"
             "}\n",
             (int)c->pre_time_idx,
             (int)c->trigger_idx,
             (int)c->limit_mode_idx);
    rc = api->file->write(api->file, CONFIG_FILE_NAME, buf);
    if (rc != PILOT_STATUS_OK) {
        ++g_err_count;
    }
}

static void cfg_load_or_default(const PilotApi *api)
{
    char buf[512];
    struct stage2_config loaded;
    int32_t schema = 0;
    int ok = 0;

    cfg_set_defaults(&loaded);
    if (api && api->file && api->file->read) {
        memset(buf, 0, sizeof(buf));
        PilotStatus rc = api->file->read(api->file, CONFIG_FILE_NAME, buf, sizeof(buf) - 1u);
        if (rc == PILOT_STATUS_OK && buf[0] != '\0') {
            int32_t t = -1, tr = -1, lm = -1;
            if (parse_json_int_key(buf, "\"schema\"", &schema) &&
                schema == 2 &&
                parse_json_int_key(buf, "\"pre_time_idx\"", &t) &&
                parse_json_int_key(buf, "\"trigger_idx\"", &tr) &&
                parse_json_int_key(buf, "\"limit_mode_idx\"", &lm) &&
                t >= 0 && t < PRE_TIME_COUNT &&
                tr >= 0 && tr < TRIGGER_COUNT &&
                lm >= 0 && lm < LIMIT_MODE_COUNT) {
                loaded.pre_time_idx = t;
                loaded.trigger_idx = tr;
                loaded.limit_mode_idx = lm;
                ok = 1;
            }
        }
    }

    pthread_mutex_lock(&g_state_lock);
    g_cfg = loaded;
    if (!ok)
        cfg_save_locked(api, &g_cfg);
    pthread_mutex_unlock(&g_state_lock);

    if (ok) {
        char msg[160];
        snprintf(msg, sizeof(msg), "loaded time=%s trig=%s mode=%s",
                 kPreTimeChoices[loaded.pre_time_idx],
                 kTriggerChoices[loaded.trigger_idx],
                 kLimitModeChoices[loaded.limit_mode_idx]);
        log_event("INFO", "CFG_LOADED", msg);
    } else {
        log_event("WARN", "CFG_FALLBACK_DEFAULT", "missing/invalid config.json; reset to 0.5s / S1 / Time");
    }
}

/* --- appFw.so base lookup --- */
#ifndef STAGE2_HOST_TEST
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
#ifdef STAGE2_HOST_TEST
    return host_test_find_appfw_base();
#else
    uintptr_t base = 0;
    (void)dl_iterate_phdr(appfw_phdr_cb, &base);
    return base;
#endif
}

/* --- Read-only AP model snapshot --- */
static int read_ap_model_snapshot(const PilotApi *api, uintptr_t base,
                                  uint32_t out_vals[4], uint8_t out_avail[4])
{
    static const uintptr_t kOffs[4] = {
        AP_BSS_TIME_SHIFT, AP_BSS_PRE_SECONDS, AP_BSS_START_TRIGGER, AP_BSS_PROHIBITED
    };
    if (!api || !api->memory_read || !base)
        return 0;
    for (size_t i = 0; i < 4u; ++i) {
        uint8_t raw[16];
        memset(raw, 0, sizeof(raw));
        if (api->memory_read(base + kOffs[i], raw, sizeof(raw)) != PILOT_STATUS_OK)
            return 0;
        out_vals[i] = rd_u32_le(raw, 0u);
        out_avail[i] = raw[12];
    }
    return 1;
}

/* --- Startup Fail-Closed Self-Test --- */
static void run_startup_selftest(const PilotApi *api)
{
    uintptr_t base = find_appfw_base();
    uint32_t ap_ok = 0;
    uint32_t cp_ok = 0;
    char msg[256];

    snprintf(msg, sizeof(msg), "appFw_base=0x%llx", (unsigned long long)base);
    log_event("INFO", "SELFTEST_START", msg);

    /* 1. Verify AP anchors (9/9) */
    if (base && api->memory_read) {
        for (size_t i = 0; i < sizeof(kApAnchors) / sizeof(kApAnchors[0]); ++i) {
            uint8_t got[8];
            memset(got, 0, sizeof(got));
            PilotStatus rc = api->memory_read(base + kApAnchors[i].offset, got, sizeof(got));
            int match = (rc == PILOT_STATUS_OK && memcmp(got, kApAnchors[i].expected, 8u) == 0);
            if (match) {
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

    /* 2. Wait up to 5s for CP ready and verify CP core anchors (5/5) */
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

    if (cp_ready) {
        for (size_t i = 0; i < sizeof(kCpCoreAnchors) / sizeof(kCpCoreAnchors[0]); ++i) {
            uint8_t got[8];
            memset(got, 0, sizeof(got));
            PilotStatus rc = api->cp_mem->read(kCpCoreAnchors[i].va, got, sizeof(got));
            int match = (rc == PILOT_STATUS_OK && memcmp(got, kCpCoreAnchors[i].stock, 8u) == 0);
            if (match) {
                ++cp_ok;
            } else {
                char hg[20];
                fmt_hex(got, 8u, hg, sizeof(hg));
                snprintf(msg, sizeof(msg), "CP mismatch %s va=0x%08llx rc=%d got=%s",
                         kCpCoreAnchors[i].name, (unsigned long long)kCpCoreAnchors[i].va, (int)rc, hg);
                log_event("ERROR", "CP_ANCHOR_FAIL", msg);
            }
        }
    } else {
        snprintf(msg, sizeof(msg), "CP not ready last_rc=%d", (int)last_rc);
        log_event("ERROR", "CP_NOT_READY", msg);
    }

    /* 3. Snapshot AP native Timeshift model (RO) */
    uint32_t ap_vals[4] = { 0, 0, 0, 0 };
    uint8_t ap_avail[4] = { 0, 0, 0, 0 };
    if (read_ap_model_snapshot(api, base, ap_vals, ap_avail)) {
        snprintf(msg, sizeof(msg),
                 "4AB=%u(av=%u) 4AC=%u(av=%u) 4AD=%u(av=%u) 1B3D=%u(av=%u)",
                 (unsigned)ap_vals[0], (unsigned)ap_avail[0],
                 (unsigned)ap_vals[1], (unsigned)ap_avail[1],
                 (unsigned)ap_vals[2], (unsigned)ap_avail[2],
                 (unsigned)ap_vals[3], (unsigned)ap_avail[3]);
        log_event("INFO", "AP_MODEL_RO", msg);
    }

    /* 4. Engage Fail-Closed lock if any anchor failed */
    int all_ok = (ap_ok == (uint32_t)(sizeof(kApAnchors) / sizeof(kApAnchors[0])) &&
                  cp_ok == (uint32_t)(sizeof(kCpCoreAnchors) / sizeof(kCpCoreAnchors[0])));

    pthread_mutex_lock(&g_state_lock);
    g_appfw_base = base;
    g_ap_matched = ap_ok;
    g_cp_matched = cp_ok;
    g_safety_ready = all_ok ? 1 : 0;
    g_safety_locked = all_ok ? 0 : 1;
    pthread_mutex_unlock(&g_state_lock);

    if (all_ok) {
        snprintf(msg, sizeof(msg), "AP=%u/9 CP=%u/5 (0 writes; Stage-2 RO armed)",
                 (unsigned)ap_ok, (unsigned)cp_ok);
        log_event("INFO", "SELFTEST_PASS", msg);
        ui_toast("PreCap S2: READY (RO Safe)", 3500u);
    } else {
        snprintf(msg, sizeof(msg), "AP=%u/9 CP=%u/5 -> FAIL-CLOSED LOCK ENGAGED",
                 (unsigned)ap_ok, (unsigned)cp_ok);
        log_event("ERROR", "SAFETY_LOCK_ENGAGED", msg);
        ui_toast("PreCap S2: SAFETY LOCKED!", 5000u);
    }
}

/* --- Deep 45s Read-Only CP Diagnostic Worker --- */
static void run_cp_deep_diag_sync(const PilotApi *api)
{
    char line[384];
    char utc[40];
    utc[0] = '\0';
    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    if (api->file && api->file->write) {
        snprintf(line, sizeof(line),
                 "=== A6700 Pre-Capture Stage-2 Deep RO Diagnostic (%s) ===\n",
                 STAGE2_VERSION);
        (void)api->file->write(api->file, DIAG_FILE_NAME, line);
    }

    struct stage2_config cfg_snap;
    pthread_mutex_lock(&g_state_lock);
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    snprintf(line, sizeof(line),
             "[DIAG_META] utc=%s cfg_time=%s(ticks=%u) cfg_trig=%s(g_f1=0x%02x) cfg_mode=%s",
             utc[0] ? utc : "no-utc",
             kPreTimeChoices[cfg_snap.pre_time_idx],
             (unsigned)kPreTimeTicks10ms[cfg_snap.pre_time_idx],
             kTriggerChoices[cfg_snap.trigger_idx],
             (unsigned)kTriggerMaskG_F1[cfg_snap.trigger_idx],
             kLimitModeChoices[cfg_snap.limit_mode_idx]);
    diag_emit(api, line);

    ui_toast("PreCap S2: Diag 45s GO (shoot Hi+)", 3500u);
    log_event("INFO", "DIAG_START", "45s read-only CP deep diagnostic started");

    /* Part 1: Read-only live CP zero-data-cave scan (0x011F0000..0x01218000) */
    uint32_t zero_blocks = 0;
    uint32_t scan_errs = 0;
    uint64_t first_zero_va = 0;
    uint64_t best_run_start = 0;
    uint32_t best_run_blocks = 0;
    uint64_t cur_run_start = 0;
    uint32_t cur_run_blocks = 0;

    for (uint32_t b = 0; b < CP_DATA_SCAN_BLOCKS; ++b) {
        uint8_t page[CP_DATA_SCAN_BLOCK_SZ];
        uint64_t va = CP_DATA_SCAN_BASE + (uint64_t)b * CP_DATA_SCAN_BLOCK_SZ;
        PilotStatus rc = api->cp_mem->read(va, page, sizeof(page));
        if (rc != PILOT_STATUS_OK) {
            ++scan_errs;
            cur_run_blocks = 0;
            continue;
        }
        int is_zero = 1;
        for (size_t k = 0; k < sizeof(page); ++k) {
            if (page[k] != 0u) {
                is_zero = 0;
                break;
            }
        }
        if (is_zero) {
            ++zero_blocks;
            if (!first_zero_va)
                first_zero_va = va;
            if (cur_run_blocks == 0u)
                cur_run_start = va;
            ++cur_run_blocks;
            if (cur_run_blocks > best_run_blocks) {
                best_run_blocks = cur_run_blocks;
                best_run_start = cur_run_start;
            }
        } else {
            cur_run_blocks = 0;
        }
    }

    snprintf(line, sizeof(line),
             "[DATA_CAVE_SCAN] range=0x%08llx..0x%08llx blocks=%u zero_blocks=%u scan_errs=%u best_run=0x%08llx(%uKB)",
             (unsigned long long)CP_DATA_SCAN_BASE,
             (unsigned long long)(CP_DATA_SCAN_BASE + (uint64_t)CP_DATA_SCAN_BLOCKS * CP_DATA_SCAN_BLOCK_SZ),
             (unsigned)CP_DATA_SCAN_BLOCKS,
             (unsigned)zero_blocks,
             (unsigned)scan_errs,
             (unsigned long long)best_run_start,
             (unsigned)(best_run_blocks * 4u));
    diag_emit(api, line);

    /* Part 2: 45-second change-driven CP telemetry with circuit breaker */
    uint8_t prev_hdr[16], prev_mode[4], prev_d30[16], prev_pool[56], prev_gf[4], prev_ctrl[48], prev_ts[12];
    int has_prev = 0;
    uint32_t changes = 0;
    uint32_t consec_err = 0;
    uint32_t total_err = 0;
    int aborted = 0;

    uint32_t peak_alloc = 0;
    uint32_t peak_refcnt = 0;
    uint32_t last_refcnt = 0;
    uint32_t seen_modes[8];
    uint32_t seen_mode_count = 0;

    for (uint32_t s = 0; s < DIAG_SAMPLE_COUNT; ++s) {
        uint8_t hdr[16], mode[4], d30[16], pool[56], gf[4], ctrl[48], ts[12];
        PilotStatus r1 = api->cp_mem->read(CP_VA_CTX_RAW_HDR, hdr, sizeof(hdr));
        PilotStatus r2 = api->cp_mem->read(CP_VA_CTX_CAP_MODE, mode, sizeof(mode));
        PilotStatus r3 = api->cp_mem->read(CP_VA_CTX_D30, d30, sizeof(d30));
        PilotStatus r4 = api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool));
        PilotStatus r5 = api->cp_mem->read(CP_VA_G_F0, gf, sizeof(gf));
        PilotStatus r6 = api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl));
        PilotStatus r7 = api->cp_mem->read(CP_VA_TS_STATE, ts, sizeof(ts));

        if (r1 == PILOT_STATUS_OK && r2 == PILOT_STATUS_OK && r3 == PILOT_STATUS_OK &&
            r4 == PILOT_STATUS_OK && r5 == PILOT_STATUS_OK && r6 == PILOT_STATUS_OK &&
            r7 == PILOT_STATUS_OK) {
            consec_err = 0;

            uint32_t cap_mode = rd_u32_le(mode, 0u);
            uint32_t hdr_id   = rd_u32_le(hdr, 0u);
            uint32_t hdr_m8   = rd_u32_le(hdr, 8u);
            uint32_t p_alloc  = rd_u32_le(pool, 0x1Cu);
            uint32_t p_ch2    = rd_u32_le(pool, 0x20u);
            uint32_t p_lim    = rd_u32_le(pool, 0x24u);
            uint32_t p_refcnt = rd_u32_le(pool, 0x2Cu);

            if (p_alloc > peak_alloc) peak_alloc = p_alloc;
            if (p_refcnt > peak_refcnt) peak_refcnt = p_refcnt;
            last_refcnt = p_refcnt;

            int known = 0;
            for (uint32_t m = 0; m < seen_mode_count; ++m) {
                if (seen_modes[m] == cap_mode) { known = 1; break; }
            }
            if (!known && seen_mode_count < 8u)
                seen_modes[seen_mode_count++] = cap_mode;

            int changed = !has_prev ||
                          memcmp(hdr, prev_hdr, sizeof(hdr)) != 0 ||
                          memcmp(mode, prev_mode, sizeof(mode)) != 0 ||
                          memcmp(d30, prev_d30, sizeof(d30)) != 0 ||
                          memcmp(pool, prev_pool, sizeof(pool)) != 0 ||
                          memcmp(gf, prev_gf, sizeof(gf)) != 0 ||
                          memcmp(ctrl, prev_ctrl, sizeof(ctrl)) != 0 ||
                          memcmp(ts, prev_ts, sizeof(ts)) != 0;

            if (changed) {
                ++changes;
                snprintf(line, sizeof(line),
                         "[T=%05ums] cap_mode=0x%x hdr=(0x%x,%u) ctxD37=0x%02x d3C=0x%x "
                         "pool=(alloc=%u,ch2=%u,lim=%u,ref=%u) G_F0..3=%02x%02x%02x%02x "
                         "ctrl=(st=%u,q=%u,m=%u,lim=%u) ts=(en=%u,cnt=%u)",
                         (unsigned)(s * DIAG_SAMPLE_MS),
                         (unsigned)cap_mode,
                         (unsigned)hdr_id, (unsigned)hdr_m8,
                         (unsigned)d30[7],
                         (unsigned)rd_u32_le(d30, 12u),
                         (unsigned)p_alloc, (unsigned)p_ch2, (unsigned)p_lim, (unsigned)p_refcnt,
                         (unsigned)gf[0], (unsigned)gf[1], (unsigned)gf[2], (unsigned)gf[3],
                         (unsigned)rd_u32_le(ctrl, 0x1Cu), (unsigned)rd_u32_le(ctrl, 0x0Cu),
                         (unsigned)rd_u32_le(ctrl, 0x14u), (unsigned)rd_u32_le(ctrl, 0x18u),
                         (unsigned)ts[4], (unsigned)rd_u32_le(ts, 0u));
                diag_emit(api, line);

                memcpy(prev_hdr, hdr, sizeof(hdr));
                memcpy(prev_mode, mode, sizeof(mode));
                memcpy(prev_d30, d30, sizeof(d30));
                memcpy(prev_pool, pool, sizeof(pool));
                memcpy(prev_gf, gf, sizeof(gf));
                memcpy(prev_ctrl, ctrl, sizeof(ctrl));
                memcpy(prev_ts, ts, sizeof(ts));
                has_prev = 1;
            }
        } else {
            ++consec_err;
            ++total_err;
            if (consec_err == 1u || consec_err >= DIAG_MAX_CONSEC_ERR) {
                snprintf(line, sizeof(line),
                         "[DIAG_READ_ERR] sample=%u consec=%u rc=%d,%d,%d,%d,%d,%d,%d",
                         (unsigned)s, (unsigned)consec_err,
                         (int)r1, (int)r2, (int)r3, (int)r4, (int)r5, (int)r6, (int)r7);
                diag_emit(api, line);
            }
            if (consec_err >= DIAG_MAX_CONSEC_ERR) {
                aborted = 1;
                break;
            }
        }
        sleep_ms(DIAG_SAMPLE_MS);
    }

    char modes_buf[96];
    size_t mp = 0;
    modes_buf[0] = '\0';
    for (uint32_t m = 0; m < seen_mode_count && mp + 12u < sizeof(modes_buf); ++m) {
        int n = snprintf(modes_buf + mp, sizeof(modes_buf) - mp, "%s0x%x",
                         m ? "," : "", (unsigned)seen_modes[m]);
        if (n > 0) mp += (size_t)n;
    }

    snprintf(line, sizeof(line),
             "[DIAG_DONE] status=%s changes=%u total_err=%u peak_alloc=%u peak_ref=%u end_ref=%u cap_modes=[%s] writes=0",
             aborted ? "ERR_ABORT" : "OK",
             (unsigned)changes, (unsigned)total_err,
             (unsigned)peak_alloc, (unsigned)peak_refcnt, (unsigned)last_refcnt,
             modes_buf[0] ? modes_buf : "none");
    diag_emit(api, line);

    if (aborted) {
        log_event("ERROR", "DIAG_ERR_ABORT", line);
        ui_toast("PreCap S2: Diag ABORT (read err)", 4500u);
    } else {
        log_event("INFO", "DIAG_DONE", line);
        ui_toast("PreCap S2: Diag DONE (safe!)", 4500u);
    }
}

static void *diag_thread_entry(void *unused)
{
    (void)unused;
    const PilotApi *api;
    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    pthread_mutex_unlock(&g_state_lock);

    if (api)
        run_cp_deep_diag_sync(api);

    pthread_mutex_lock(&g_state_lock);
    g_diag_running = 0;
    pthread_mutex_unlock(&g_state_lock);
    return NULL;
}

/* --- Menu UI callbacks --- */
static void on_pre_time_change(PilotUiOption *opt, void *user)
{
    (void)user;
    if (!opt || opt->value < 0 || opt->value >= PRE_TIME_COUNT)
        return;
    const PilotApi *api;
    char msg[128];

    pthread_mutex_lock(&g_state_lock);
    g_cfg.pre_time_idx = opt->value;
    api = g_api;
    cfg_save_locked(api, &g_cfg);
    pthread_mutex_unlock(&g_state_lock);

    snprintf(msg, sizeof(msg), "PreCap Time -> %s (ticks=%u)",
             kPreTimeChoices[opt->value], (unsigned)kPreTimeTicks10ms[opt->value]);
    log_event("INFO", "OPT_TIME", msg);
    ui_toast(msg, 2500u);
}

static void on_trigger_change(PilotUiOption *opt, void *user)
{
    (void)user;
    if (!opt || opt->value < 0 || opt->value >= TRIGGER_COUNT)
        return;
    const PilotApi *api;
    char msg[128];

    pthread_mutex_lock(&g_state_lock);
    g_cfg.trigger_idx = opt->value;
    api = g_api;
    cfg_save_locked(api, &g_cfg);
    pthread_mutex_unlock(&g_state_lock);

    snprintf(msg, sizeof(msg), "PreCap Trig -> %s (0x%02x)",
             kTriggerChoices[opt->value], (unsigned)kTriggerMaskG_F1[opt->value]);
    log_event("INFO", "OPT_TRIG", msg);
    ui_toast(msg, 2500u);
}

static void on_limit_mode_change(PilotUiOption *opt, void *user)
{
    (void)user;
    if (!opt || opt->value < 0 || opt->value >= LIMIT_MODE_COUNT)
        return;
    const PilotApi *api;
    char msg[128];

    pthread_mutex_lock(&g_state_lock);
    g_cfg.limit_mode_idx = opt->value;
    api = g_api;
    cfg_save_locked(api, &g_cfg);
    pthread_mutex_unlock(&g_state_lock);

    snprintf(msg, sizeof(msg), "PreCap Mode -> %s", kLimitModeChoices[opt->value]);
    log_event("INFO", "OPT_MODE", msg);
    ui_toast(msg, 2500u);
}

static void on_run_diag_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    const PilotApi *api;
    int locked, ready, running, safe_stop;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    locked = g_safety_locked;
    ready = g_safety_ready;
    running = g_diag_running;
    safe_stop = g_safe_stop;
    if (!safe_stop && !locked && ready && !running && api && api->cp_mem && api->cp_mem->read) {
        g_diag_running = 1;
    } else {
        pthread_mutex_unlock(&g_state_lock);
        if (safe_stop) {
            ui_toast("PreCap S2: SAFE_STOP active", 3000u);
        } else if (locked) {
            log_event("WARN", "DIAG_REFUSED", "refused due to FAIL-CLOSED safety lock");
            ui_toast("PreCap S2: REFUSED (Safety Lock)", 3000u);
        } else if (!ready) {
            ui_toast("PreCap S2: Still initializing...", 2500u);
        } else if (running) {
            ui_toast("PreCap S2: Diag already running", 2500u);
        } else {
            ui_toast("PreCap S2: CP read unavailable", 3000u);
        }
        return;
    }
    pthread_mutex_unlock(&g_state_lock);

#ifdef STAGE2_HOST_TEST
    (void)diag_thread_entry(NULL);
#else
    pthread_t tid;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_diag_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        log_event("ERROR", "DIAG_THREAD_FAIL", "pthread_attr_init failed");
        ui_toast("PreCap S2: Thread init err", 3000u);
        return;
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, diag_thread_entry, NULL);
    (void)pthread_attr_destroy(&attr);
    if (rc != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_diag_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        log_event("ERROR", "DIAG_THREAD_FAIL", "pthread_create failed");
        ui_toast("PreCap S2: Thread create err", 3000u);
    }
#endif
}

static void on_show_status_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    const PilotApi *api;
    uintptr_t base;
    uint32_t ap_m, cp_m;
    int locked, ready;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    base = g_appfw_base;
    ap_m = g_ap_matched;
    cp_m = g_cp_matched;
    locked = g_safety_locked;
    ready = g_safety_ready;
    pthread_mutex_unlock(&g_state_lock);

    uint32_t vals[4] = { 0, 0, 0, 0 };
    uint8_t av[4] = { 0, 0, 0, 0 };
    char toast[156];

    if (read_ap_model_snapshot(api, base, vals, av)) {
        snprintf(toast, sizeof(toast),
                 "S2 %s AP:%u/9 CP:%u/5 4AB=%u 4AC=%u 1B3D=%u",
                 locked ? "LOCK" : (ready ? "OK" : "INIT"),
                 (unsigned)ap_m, (unsigned)cp_m,
                 (unsigned)vals[0], (unsigned)vals[1], (unsigned)vals[3]);
    } else {
        snprintf(toast, sizeof(toast),
                 "S2 %s AP:%u/9 CP:%u/5 (AP read err)",
                 locked ? "LOCK" : (ready ? "OK" : "INIT"),
                 (unsigned)ap_m, (unsigned)cp_m);
    }
    log_event("INFO", "STATUS_CHECK", toast);
    ui_toast(toast, 4000u);
}

static PilotUiOption g_menu_options[5] = {
    {
        .label = "Pre-Shoot Time",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 3,
        .choices = kPreTimeChoices,
        .choice_count = PRE_TIME_COUNT,
        .action_text = NULL,
        .on_change = on_pre_time_change,
        .user = NULL,
    },
    {
        .label = "Start Trigger",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 0,
        .choices = kTriggerChoices,
        .choice_count = TRIGGER_COUNT,
        .action_text = NULL,
        .on_change = on_trigger_change,
        .user = NULL,
    },
    {
        .label = "Limit Mode",
        .kind = PILOT_UI_OPT_ENUM,
        .value = 0,
        .choices = kLimitModeChoices,
        .choice_count = LIMIT_MODE_COUNT,
        .action_text = NULL,
        .on_change = on_limit_mode_change,
        .user = NULL,
    },
    {
        .label = "Run 45s CP Deep Diag",
        .kind = PILOT_UI_OPT_ACTION,
        .value = 0,
        .choices = NULL,
        .choice_count = 0,
        .action_text = "Start (RO)",
        .on_change = on_run_diag_action,
        .user = NULL,
    },
    {
        .label = "Show Status / AP RO",
        .kind = PILOT_UI_OPT_ACTION,
        .value = 0,
        .choices = NULL,
        .choice_count = 0,
        .action_text = "Check",
        .on_change = on_show_status_action,
        .user = NULL,
    },
};

static void *startup_worker(void *unused)
{
    (void)unused;
    const PilotApi *api;

    sleep_ms(2500u);

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    pthread_mutex_unlock(&g_state_lock);

    if (!api)
        return NULL;

    /* Check optional kill-switch file before touching AP/CP memory */
    if (api->file && api->file->read) {
        char ks[16];
        memset(ks, 0, sizeof(ks));
        if (api->file->read(api->file, KILL_SWITCH_FILE, ks, sizeof(ks) - 1u) == PILOT_STATUS_OK) {
            pthread_mutex_lock(&g_state_lock);
            g_safe_stop = 1;
            g_safety_locked = 1;
            pthread_mutex_unlock(&g_state_lock);
            log_event("WARN", "SAFE_STOP_ACTIVE", "SAFE_STOP kill-switch file present; module dormant");
            ui_toast("PreCap S2: SAFE_STOP (dormant)", 3500u);
            return NULL;
        }
    }

    run_startup_selftest(api);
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
    g_safety_ready = 0;
    g_safety_locked = 0;
    g_diag_running = 0;
    g_ui_registered = 0;
    g_log_lines = 0;
    g_err_count = 0;
    pthread_mutex_unlock(&g_state_lock);

    if (api->file && api->file->write) {
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "=== A6700 Pre-Capture Stage-2 Log (%s) ===\n", STAGE2_VERSION);
        (void)api->file->write(api->file, LOG_FILE_NAME, hdr);
    }

    if (api->log && api->log->print)
        (void)api->log->print("PRECAP_STAGE2_INIT v2.0.0 ro_safe=1");

    {
        char env[160];
        snprintf(env, sizeof(env), "pilot_ver=%s abi=%u flags=0x%08x",
                 api->version_string ? api->version_string : "null",
                 (unsigned)api->abi_version,
                 (unsigned)api->feature_flags);
        log_event("INFO", "INIT", env);
    }

    /* Load config with safe fallback */
    cfg_load_or_default(api);

    /* Sync loaded config to menu UI options and register (graceful fallback if UI absent) */
    pthread_mutex_lock(&g_state_lock);
    g_menu_options[0].value = g_cfg.pre_time_idx;
    g_menu_options[1].value = g_cfg.trigger_idx;
    g_menu_options[2].value = g_cfg.limit_mode_idx;
    pthread_mutex_unlock(&g_state_lock);

    PilotStatus ui_rc = ui_register(MODULE_UI_NAME, g_menu_options,
                                    sizeof(g_menu_options) / sizeof(g_menu_options[0]));
    if (ui_rc == PILOT_STATUS_OK) {
        pthread_mutex_lock(&g_state_lock);
        g_ui_registered = 1;
        pthread_mutex_unlock(&g_state_lock);
        log_event("INFO", "UI_REGISTERED", "5 options registered with pilot_menu_ui.so");
    } else {
        char umsg[96];
        snprintf(umsg, sizeof(umsg), "pilot_menu_ui absent/unavailable rc=%d (degraded OK)", (int)ui_rc);
        log_event("WARN", "UI_NOT_LOADED", umsg);
    }

#ifdef STAGE2_HOST_TEST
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

#ifdef STAGE2_HOST_TEST
/* Test-only accessors to drive callbacks and inspect internal state cleanly */
void stage2_test_reset(void)
{
    pthread_mutex_lock(&g_state_lock);
    g_api = NULL;
    g_started = 0;
    g_safe_stop = 0;
    g_safety_ready = 0;
    g_safety_locked = 0;
    g_diag_running = 0;
    g_ui_registered = 0;
    g_appfw_base = 0;
    g_ap_matched = 0;
    g_cp_matched = 0;
    g_log_lines = 0;
    g_err_count = 0;
    cfg_set_defaults(&g_cfg);
    pthread_mutex_unlock(&g_state_lock);
}
int stage2_test_is_ready(void) { return g_safety_ready; }
int stage2_test_is_locked(void) { return g_safety_locked; }
int stage2_test_is_safe_stop(void) { return g_safe_stop; }
int stage2_test_is_ui_registered(void) { return g_ui_registered; }
PilotUiOption *stage2_test_get_options(size_t *n) { if (n) *n = 5u; return g_menu_options; }
#endif

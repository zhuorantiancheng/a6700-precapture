/*
 * Sony ILCE-6700 (Ver.2.00) Pre-Capture Stage-3 Controlled Module (Pilot ABI 2)
 *
 * SAFETY CONTRACT (Stage 3):
 *   - 0 flash writes; 0 AP firmware patches; 0 CP code patches.
 *     (NEVER invokes memory_patch or cp_mem->patch.)
 *   - ONLY writes the 4 verified CP data RAM bytes G+0xF0..0xF3 (0x0199EF90..0x0199EF93)
 *     via /dev/pcidma (api->cp_mem->write) when explicitly enabled by the user
 *     in the Pilot menu AND all safety preconditions hold.
 *   - Boot-Default OFF: every boot starts with Pre-Capture OFF (0 writes on boot).
 *   - Fail-Closed: requires AP 9/9 + CP 5/5 byte-exact anchor match, absence of
 *     SAFE_STOP kill-switch, and idle TimeshiftQueueController (st==0 && q==0)
 *     before arming or disarming.
 *   - Readback verification + automatic zero-rollback on write/verify error.
 *   - Bounded structured logging + 45s 100ms-resolution read-only CP trace.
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

#define STAGE3_VERSION        "stage3-precap-v3.0.0"
#define MODULE_UI_NAME        "pilot_precapture_ctrl.so"
#define CONFIG_FILE_NAME      "config.json"
#define LOG_FILE_NAME         "stage3_log.txt"
#define TRACE_FILE_NAME       "precap_trace.txt"
#define KILL_SWITCH_FILE      "SAFE_STOP"

#define MAX_LOG_LINES         1000u
#define TRACE_SAMPLE_COUNT    450u   /* 450 * 100ms = 45 seconds */
#define TRACE_SAMPLE_MS       100u
#define TRACE_MAX_CONSEC_ERR  10u
#define POOL_WARN_REFCNT      18u    /* warn if active RAW refcnt approaches lim=24 */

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

/* --- A6700 Ver.2.00 CP core anchors (absolute CP VA) --- */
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

/* CP addresses */
#define CP_VA_READY_PROBE      0x0199ECBCull /* 16B */
#define CP_VA_CTX_RAW_HDR      0x01684340ull /* 16B */
#define CP_VA_CTX_CAP_MODE     0x016844A0ull /* 4B:  ctx_raw[0x160] checked by fn_b1b378 */
#define CP_VA_CTX_D30          0x01685078ull /* 16B: ctx[0xD37] at +7 (0x0168507F) */
#define CP_VA_RAW_POOL_FULL    0x0198AE7Cull /* 56B: +0x1C alloc, +0x20 ch2, +0x24 lim, +0x2C ref */
#define CP_VA_G_F0             0x0199EF90ull /* 4B:  ONLY writable target in Stage 3! */
#define CP_VA_CTRL             0x0199176Cull /* 48B: TimeshiftQueueController */
#define CP_VA_TS_STATE         0x019917A4ull /* 12B: count, enable, frc */

/* --- Menu option tables --- */
enum {
    PRE_TIME_COUNT   = 6,
    TRIGGER_COUNT    = 3,
    LIMIT_MODE_COUNT = 3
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
    "Count(Safe 5f)", "Count(10f)", "Time (ms)"
};

struct stage3_config {
    int32_t pre_time_idx;   /* default 3 = 0.5s */
    int32_t trigger_idx;    /* default 0 = S1 */
    int32_t limit_mode_idx; /* default 0 = Count(Safe 5f) for conservative first test */
};

/* --- Module state (guarded by g_state_lock) --- */
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
static const PilotApi *g_api = NULL;
static int g_started = 0;
static int g_safe_stop = 0;
static int g_safety_ready = 0;
static int g_safety_locked = 0;
static int g_precap_armed = 0; /* ALWAYS 0 on boot! */
static int g_trace_running = 0;
static int g_ui_registered = 0;
static uintptr_t g_appfw_base = 0;
static uint32_t g_ap_matched = 0;
static uint32_t g_cp_matched = 0;
static uint32_t g_log_lines = 0;
static uint32_t g_err_count = 0;
static uint8_t g_last_gf[4] = { 0, 0, 0, 0 };
static struct stage3_config g_cfg = { 3, 0, 0 };

/* Forward declaration for syncing menu option array */
static PilotUiOption g_menu_options[6];

#ifdef STAGE3_HOST_TEST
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
#ifdef STAGE3_HOST_TEST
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
#ifdef STAGE3_HOST_TEST
    (void)host_test_ui_show_text(msg, ms);
#else
    (void)pilot_ui_show_text(msg, ms);
#endif
}

static PilotStatus ui_register(const char *name, PilotUiOption *opts, size_t count)
{
#ifdef STAGE3_HOST_TEST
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

static void trace_emit(const PilotApi *api, const char *line)
{
    char with_nl[512];
    if (!api || !line)
        return;
    if (api->mlog && api->mlog->print)
        (void)api->mlog->print(api->mlog, line);
    if (api->file && api->file->append) {
        int n = snprintf(with_nl, sizeof(with_nl), "%s\n", line);
        if (n > 0)
            (void)api->file->append(api->file, TRACE_FILE_NAME, with_nl);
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

/* --- Config load/save (no glibc >=2.26 symbols) --- */
static void cfg_set_defaults(struct stage3_config *c)
{
    c->pre_time_idx = 3;   /* 0.5s */
    c->trigger_idx = 0;    /* Half-Press(S1) */
    c->limit_mode_idx = 0; /* Count(Safe 5f) */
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

static void cfg_save_locked(const PilotApi *api, const struct stage3_config *c)
{
    char buf[256];
    if (!api || !api->file || !api->file->write)
        return;
    snprintf(buf, sizeof(buf),
             "{\n"
             "  \"schema\": 3,\n"
             "  \"pre_time_idx\": %d,\n"
             "  \"trigger_idx\": %d,\n"
             "  \"limit_mode_idx\": %d\n"
             "}\n",
             (int)c->pre_time_idx,
             (int)c->trigger_idx,
             (int)c->limit_mode_idx);
    if (api->file->write(api->file, CONFIG_FILE_NAME, buf) != PILOT_STATUS_OK)
        ++g_err_count;
}

static void cfg_load_or_default(const PilotApi *api)
{
    char buf[512];
    struct stage3_config loaded;
    int32_t schema = 0;
    int ok = 0;

    cfg_set_defaults(&loaded);
    if (api && api->file && api->file->read) {
        memset(buf, 0, sizeof(buf));
        PilotStatus rc = api->file->read(api->file, CONFIG_FILE_NAME, buf, sizeof(buf) - 1u);
        if (rc == PILOT_STATUS_OK && buf[0] != '\0') {
            int32_t t = -1, tr = -1, lm = -1;
            if (parse_json_int_key(buf, "\"schema\"", &schema) &&
                schema == 3 &&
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
        snprintf(msg, sizeof(msg), "loaded time=%s trig=%s mode=%s (boot armed=OFF)",
                 kPreTimeChoices[loaded.pre_time_idx],
                 kTriggerChoices[loaded.trigger_idx],
                 kLimitModeChoices[loaded.limit_mode_idx]);
        log_event("INFO", "CFG_LOADED", msg);
    } else {
        log_event("WARN", "CFG_FALLBACK_DEFAULT", "init/reset config.json -> 0.5s / S1 / Count(Safe 5f); boot armed=OFF");
    }
}

/* --- appFw.so base lookup --- */
#ifndef STAGE3_HOST_TEST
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
#ifdef STAGE3_HOST_TEST
    return host_test_find_appfw_base();
#else
    uintptr_t base = 0;
    (void)dl_iterate_phdr(appfw_phdr_cb, &base);
    return base;
#endif
}

/* --- Build desired 4-byte G+0xF0..0xF3 payload --- */
static void compute_target_gf(int arm, const struct stage3_config *c, uint8_t out[4])
{
    if (!arm || !c) {
        out[0] = 0x00u;
        out[1] = 0x00u;
        out[2] = 0x00u;
        out[3] = 0x00u;
        return;
    }
    /* G+0xF0: bit4 (0x10) enables fn_b1b378 -> ctx[0xD37]=1 -> kind=2.
     * Keep bits 0/1 (debug logs) and bit 7 (debug bypass) strictly 0. */
    out[0] = 0x10u;
    /* G+0xF1: bit0 master + trigger selector (0x11=S1, 0x21=AF-ON, 0x41=Both) */
    out[1] = kTriggerMaskG_F1[c->trigger_idx];
    if (c->limit_mode_idx == 0) {
        /* Conservative Count(Safe 5f): ctrl->mode=1, ctrl->limit=5 frames */
        out[2] = 0x00u;
        out[3] = 5u;
    } else if (c->limit_mode_idx == 1) {
        /* Count(10f): ctrl->mode=1, ctrl->limit=10 frames */
        out[2] = 0x00u;
        out[3] = 10u;
    } else {
        /* Time(ms): ctrl->mode=0, ctrl->limit = G+0xF3 * 10 ms */
        out[2] = 0x01u;
        out[3] = kPreTimeTicks10ms[c->pre_time_idx];
    }
}

/* --- Guarded CP G+0xF0..0xF3 writer with idle-check, readback verify & rollback --- */
static int apply_cp_precap_state(int want_arm, const struct stage3_config *cfg_in,
                                 char *toast_out, size_t toast_cap)
{
    const PilotApi *api;
    int safe_stop, locked, ready;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    safe_stop = g_safe_stop;
    locked = g_safety_locked;
    ready = g_safety_ready;
    pthread_mutex_unlock(&g_state_lock);

    if (safe_stop) {
        snprintf(toast_out, toast_cap, "PreCap S3: SAFE_STOP active");
        log_event("WARN", "CP_APPLY_REFUSED", "SAFE_STOP active");
        return 0;
    }
    if (locked || !ready) {
        snprintf(toast_out, toast_cap, "PreCap S3: REFUSED (Safety Lock)");
        log_event("WARN", "CP_APPLY_REFUSED", "safety self-test not ready or locked");
        return 0;
    }
    if (!api || !api->cp_mem || !api->cp_mem->read || !api->cp_mem->write) {
        snprintf(toast_out, toast_cap, "PreCap S3: CP write unavailable");
        log_event("ERROR", "CP_APPLY_ERR", "cp_mem read/write API missing");
        return 0;
    }

    /* Pre-check 1: ensure TimeshiftQueueController is idle (st==0 && q==0) */
    uint8_t ctrl[48];
    memset(ctrl, 0, sizeof(ctrl));
    PilotStatus r_ctrl = api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl));
    if (r_ctrl != PILOT_STATUS_OK) {
        char msg[128];
        snprintf(msg, sizeof(msg), "failed to read ctrl before write rc=%d", (int)r_ctrl);
        log_event("ERROR", "CP_PRECHECK_FAIL", msg);
        snprintf(toast_out, toast_cap, "PreCap S3: CP read err (%d)", (int)r_ctrl);
        return 0;
    }
    uint32_t ctrl_st = rd_u32_le(ctrl, 0x1Cu);
    uint32_t ctrl_q  = rd_u32_le(ctrl, 0x0Cu);
    if (ctrl_st != 0u || ctrl_q != 0u) {
        char msg[128];
        snprintf(msg, sizeof(msg), "refused while controller busy st=%u q=%u",
                 (unsigned)ctrl_st, (unsigned)ctrl_q);
        log_event("WARN", "CP_BUSY_REFUSED", msg);
        snprintf(toast_out, toast_cap, "PreCap S3: Busy (q=%u), wait!", (unsigned)ctrl_q);
        return 0;
    }

    /* Pre-check 2: read current G+0xF0..0xF3 before modifying */
    uint8_t before[4] = { 0, 0, 0, 0 };
    PilotStatus r_bef = api->cp_mem->read(CP_VA_G_F0, before, sizeof(before));
    if (r_bef != PILOT_STATUS_OK) {
        log_event("ERROR", "CP_PRECHECK_FAIL", "failed to read G+0xF0 before write");
        snprintf(toast_out, toast_cap, "PreCap S3: G_F0 read err");
        return 0;
    }

    uint8_t target[4];
    compute_target_gf(want_arm, cfg_in, target);

    /* Write ONLY the 4 bytes at 0x0199EF90 (CP data RAM via /dev/pcidma) */
    PilotStatus w_rc = api->cp_mem->write(CP_VA_G_F0, target, sizeof(target));
    uint8_t verify[4] = { 0xFFu, 0xFFu, 0xFFu, 0xFFu };
    PilotStatus v_rc = (w_rc == PILOT_STATUS_OK)
                       ? api->cp_mem->read(CP_VA_G_F0, verify, sizeof(verify))
                       : PILOT_STATUS_IO;

    if (w_rc != PILOT_STATUS_OK || v_rc != PILOT_STATUS_OK ||
        memcmp(verify, target, sizeof(target)) != 0) {
        /* Attempt immediate zero-rollback to stock 00 00 00 00 */
        static const uint8_t kZero[4] = { 0, 0, 0, 0 };
        PilotStatus rb_rc = api->cp_mem->write(CP_VA_G_F0, kZero, sizeof(kZero));
        char msg[220];
        snprintf(msg, sizeof(msg),
                 "write/verify failed w_rc=%d v_rc=%d want=%02x%02x%02x%02x got=%02x%02x%02x%02x rb_rc=%d",
                 (int)w_rc, (int)v_rc,
                 target[0], target[1], target[2], target[3],
                 verify[0], verify[1], verify[2], verify[3], (int)rb_rc);
        log_event("ERROR", "CP_WRITE_VERIFY_FAIL", msg);
        pthread_mutex_lock(&g_state_lock);
        g_precap_armed = 0;
        memset(g_last_gf, 0, sizeof(g_last_gf));
        g_menu_options[0].value = 0;
        ++g_err_count;
        pthread_mutex_unlock(&g_state_lock);
        snprintf(toast_out, toast_cap, "PreCap S3: WRITE ERR -> OFF");
        return 0;
    }

    pthread_mutex_lock(&g_state_lock);
    g_precap_armed = want_arm ? 1 : 0;
    memcpy(g_last_gf, verify, sizeof(g_last_gf));
    pthread_mutex_unlock(&g_state_lock);

    {
        char msg[192];
        snprintf(msg, sizeof(msg),
                 "arm=%d G_F0..3 %02x%02x%02x%02x -> %02x%02x%02x%02x (readback OK)",
                 want_arm ? 1 : 0,
                 before[0], before[1], before[2], before[3],
                 verify[0], verify[1], verify[2], verify[3]);
        log_event("INFO", want_arm ? "PRECAP_ARMED" : "PRECAP_DISARMED", msg);
    }

    if (want_arm) {
        if (cfg_in->limit_mode_idx == 2) {
            snprintf(toast_out, toast_cap, "PreCap ON: %s %s (0x%02x)",
                     kPreTimeChoices[cfg_in->pre_time_idx],
                     kTriggerChoices[cfg_in->trigger_idx],
                     (unsigned)verify[1]);
        } else {
            snprintf(toast_out, toast_cap, "PreCap ON: %s %s (0x%02x)",
                     kLimitModeChoices[cfg_in->limit_mode_idx],
                     kTriggerChoices[cfg_in->trigger_idx],
                     (unsigned)verify[1]);
        }
    } else {
        snprintf(toast_out, toast_cap, "PreCap OFF (G_F0..3=00000000)");
    }
    return 1;
}

/* --- Startup Fail-Closed Self-Test (strictly 0 writes!) --- */
static void run_startup_selftest(const PilotApi *api)
{
    uintptr_t base = find_appfw_base();
    uint32_t ap_ok = 0;
    uint32_t cp_ok = 0;
    char msg[256];

    snprintf(msg, sizeof(msg), "appFw_base=0x%llx (boot armed=OFF, 0 writes)", (unsigned long long)base);
    log_event("INFO", "SELFTEST_START", msg);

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
        (void)api->cp_mem->read(CP_VA_G_F0, boot_gf, sizeof(boot_gf));
    } else {
        snprintf(msg, sizeof(msg), "CP not ready last_rc=%d", (int)last_rc);
        log_event("ERROR", "CP_NOT_READY", msg);
    }

    int all_ok = (ap_ok == (uint32_t)(sizeof(kApAnchors) / sizeof(kApAnchors[0])) &&
                  cp_ok == (uint32_t)(sizeof(kCpCoreAnchors) / sizeof(kCpCoreAnchors[0])));

    pthread_mutex_lock(&g_state_lock);
    g_appfw_base = base;
    g_ap_matched = ap_ok;
    g_cp_matched = cp_ok;
    g_safety_ready = all_ok ? 1 : 0;
    g_safety_locked = all_ok ? 0 : 1;
    memcpy(g_last_gf, boot_gf, sizeof(g_last_gf));
    pthread_mutex_unlock(&g_state_lock);

    if (all_ok) {
        snprintf(msg, sizeof(msg), "AP=%u/9 CP=%u/5 boot_G_F0..3=%02x%02x%02x%02x (OFF by default)",
                 (unsigned)ap_ok, (unsigned)cp_ok,
                 boot_gf[0], boot_gf[1], boot_gf[2], boot_gf[3]);
        log_event("INFO", "SELFTEST_PASS", msg);
        ui_toast("PreCap S3: READY (OFF)", 3500u);
    } else {
        snprintf(msg, sizeof(msg), "AP=%u/9 CP=%u/5 -> FAIL-CLOSED LOCK ENGAGED",
                 (unsigned)ap_ok, (unsigned)cp_ok);
        log_event("ERROR", "SAFETY_LOCK_ENGAGED", msg);
        ui_toast("PreCap S3: SAFETY LOCKED!", 5000u);
    }
}

/* --- 45s 100ms-resolution Read-Only Pre-Capture Telemetry Trace --- */
static void run_precap_trace_sync(const PilotApi *api)
{
    char line[384];
    char utc[40];
    utc[0] = '\0';
    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    if (api->file && api->file->write) {
        snprintf(line, sizeof(line),
                 "=== A6700 Pre-Capture Stage-3 Live Trace (%s) ===\n",
                 STAGE3_VERSION);
        (void)api->file->write(api->file, TRACE_FILE_NAME, line);
    }

    int armed;
    struct stage3_config cfg_snap;
    pthread_mutex_lock(&g_state_lock);
    armed = g_precap_armed;
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    snprintf(line, sizeof(line),
             "[TRACE_META] utc=%s armed=%d mode=%s time=%s trig=%s",
             utc[0] ? utc : "no-utc",
             armed,
             kLimitModeChoices[cfg_snap.limit_mode_idx],
             kPreTimeChoices[cfg_snap.pre_time_idx],
             kTriggerChoices[cfg_snap.trigger_idx]);
    trace_emit(api, line);

    ui_toast("PreCap S3: Trace 45s GO!", 3000u);
    log_event("INFO", "TRACE_START", line);

    uint8_t prev_mode[4], prev_d30[16], prev_pool[56], prev_gf[4], prev_ctrl[48], prev_ts[12];
    int has_prev = 0;
    uint32_t changes = 0;
    uint32_t consec_err = 0;
    uint32_t total_err = 0;
    int aborted = 0;
    int saw_d37 = 0;
    int saw_ts_en = 0;
    int pool_warned = 0;
    uint32_t peak_q = 0;
    uint32_t peak_ref = 0;
    uint32_t end_ref = 0;
    uint32_t end_q = 0;

    for (uint32_t s = 0; s < TRACE_SAMPLE_COUNT; ++s) {
        uint8_t mode[4], d30[16], pool[56], gf[4], ctrl[48], ts[12];
        PilotStatus r1 = api->cp_mem->read(CP_VA_CTX_CAP_MODE, mode, sizeof(mode));
        PilotStatus r2 = api->cp_mem->read(CP_VA_CTX_D30, d30, sizeof(d30));
        PilotStatus r3 = api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool));
        PilotStatus r4 = api->cp_mem->read(CP_VA_G_F0, gf, sizeof(gf));
        PilotStatus r5 = api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl));
        PilotStatus r6 = api->cp_mem->read(CP_VA_TS_STATE, ts, sizeof(ts));

        if (r1 == PILOT_STATUS_OK && r2 == PILOT_STATUS_OK && r3 == PILOT_STATUS_OK &&
            r4 == PILOT_STATUS_OK && r5 == PILOT_STATUS_OK && r6 == PILOT_STATUS_OK) {
            consec_err = 0;

            uint32_t cap_mode = rd_u32_le(mode, 0u);
            uint32_t p_alloc  = rd_u32_le(pool, 0x1Cu);
            uint32_t p_lim    = rd_u32_le(pool, 0x24u);
            uint32_t p_ref    = rd_u32_le(pool, 0x2Cu);
            uint32_t ctrl_st  = rd_u32_le(ctrl, 0x1Cu);
            uint32_t ctrl_q   = rd_u32_le(ctrl, 0x0Cu);
            uint32_t ctrl_m   = rd_u32_le(ctrl, 0x14u);
            uint32_t ctrl_lim = rd_u32_le(ctrl, 0x18u);
            uint32_t ts_cnt   = rd_u32_le(ts, 0u);
            uint32_t ts_frc   = rd_u32_le(ts, 8u);

            if (d30[7] != 0u) saw_d37 = 1;
            if (ts[4] != 0u) saw_ts_en = 1;
            if (ctrl_q > peak_q) peak_q = ctrl_q;
            if (p_ref > peak_ref) peak_ref = p_ref;
            end_ref = p_ref;
            end_q = ctrl_q;

            if (!pool_warned && p_ref >= POOL_WARN_REFCNT) {
                pool_warned = 1;
                snprintf(line, sizeof(line), "[POOL_WARN] T=%05ums p_ref=%u near lim=%u",
                         (unsigned)(s * TRACE_SAMPLE_MS), (unsigned)p_ref, (unsigned)p_lim);
                trace_emit(api, line);
                log_event("WARN", "POOL_PRESSURE_HIGH", line);
            }

            int changed = !has_prev ||
                          memcmp(mode, prev_mode, sizeof(mode)) != 0 ||
                          memcmp(d30, prev_d30, sizeof(d30)) != 0 ||
                          memcmp(pool, prev_pool, sizeof(pool)) != 0 ||
                          memcmp(gf, prev_gf, sizeof(gf)) != 0 ||
                          memcmp(ctrl, prev_ctrl, sizeof(ctrl)) != 0 ||
                          memcmp(ts, prev_ts, sizeof(ts)) != 0;

            if (changed && changes < 260u) {
                ++changes;
                snprintf(line, sizeof(line),
                         "[T=%05ums] cap=0x%x d37=0x%02x d3C=0x%x G=%02x%02x%02x%02x "
                         "ctrl=(st=%u,q=%u,m=%u,lim=%u) ts=(en=%u,cnt=%u,frc=0x%x) pool=(a=%u,lim=%u,ref=%u)",
                         (unsigned)(s * TRACE_SAMPLE_MS),
                         (unsigned)cap_mode, (unsigned)d30[7], (unsigned)rd_u32_le(d30, 12u),
                         gf[0], gf[1], gf[2], gf[3],
                         (unsigned)ctrl_st, (unsigned)ctrl_q, (unsigned)ctrl_m, (unsigned)ctrl_lim,
                         (unsigned)ts[4], (unsigned)ts_cnt, (unsigned)ts_frc,
                         (unsigned)p_alloc, (unsigned)p_lim, (unsigned)p_ref);
                trace_emit(api, line);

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
            if (consec_err == 1u || consec_err >= TRACE_MAX_CONSEC_ERR) {
                snprintf(line, sizeof(line), "[TRACE_READ_ERR] s=%u consec=%u rc=%d,%d,%d,%d,%d,%d",
                         (unsigned)s, (unsigned)consec_err,
                         (int)r1, (int)r2, (int)r3, (int)r4, (int)r5, (int)r6);
                trace_emit(api, line);
            }
            if (consec_err >= TRACE_MAX_CONSEC_ERR) {
                aborted = 1;
                break;
            }
        }
        sleep_ms(TRACE_SAMPLE_MS);
    }

    snprintf(line, sizeof(line),
             "[TRACE_DONE] status=%s changes=%u errs=%u saw_d37=%d saw_ts_en=%d peak_q=%u end_q=%u peak_ref=%u end_ref=%u",
             aborted ? "ERR_ABORT" : "OK",
             (unsigned)changes, (unsigned)total_err,
             saw_d37, saw_ts_en,
             (unsigned)peak_q, (unsigned)end_q,
             (unsigned)peak_ref, (unsigned)end_ref);
    trace_emit(api, line);

    if (aborted) {
        log_event("ERROR", "TRACE_ERR_ABORT", line);
        ui_toast("PreCap S3: Trace ABORT (err)", 4500u);
    } else {
        log_event("INFO", "TRACE_DONE", line);
        ui_toast("PreCap S3: Trace DONE!", 4500u);
    }
}

static void *trace_thread_entry(void *unused)
{
    (void)unused;
    const PilotApi *api;
    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    pthread_mutex_unlock(&g_state_lock);
    if (api)
        run_precap_trace_sync(api);
    pthread_mutex_lock(&g_state_lock);
    g_trace_running = 0;
    pthread_mutex_unlock(&g_state_lock);
    return NULL;
}

/* --- Menu callbacks --- */
static void on_precap_toggle(PilotUiOption *opt, void *user)
{
    (void)user;
    if (!opt)
        return;
    int want_arm = (opt->value != 0) ? 1 : 0;
    struct stage3_config cfg_snap;
    char toast[156];

    pthread_mutex_lock(&g_state_lock);
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    if (!apply_cp_precap_state(want_arm, &cfg_snap, toast, sizeof(toast))) {
        /* Revert option UI value to actual armed state */
        pthread_mutex_lock(&g_state_lock);
        opt->value = g_precap_armed;
        pthread_mutex_unlock(&g_state_lock);
    }
    ui_toast(toast, 3500u);
}

static void apply_if_currently_armed(const char *fallback_toast)
{
    int armed;
    struct stage3_config cfg_snap;
    char toast[156];

    pthread_mutex_lock(&g_state_lock);
    armed = g_precap_armed;
    cfg_snap = g_cfg;
    pthread_mutex_unlock(&g_state_lock);

    if (armed) {
        (void)apply_cp_precap_state(1, &cfg_snap, toast, sizeof(toast));
        ui_toast(toast, 3000u);
    } else {
        ui_toast(fallback_toast, 2500u);
    }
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
    apply_if_currently_armed(msg);
}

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

    snprintf(msg, sizeof(msg), "PreCap Time -> %s", kPreTimeChoices[opt->value]);
    log_event("INFO", "OPT_TIME", msg);
    apply_if_currently_armed(msg);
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

    snprintf(msg, sizeof(msg), "PreCap Trig -> %s", kTriggerChoices[opt->value]);
    log_event("INFO", "OPT_TRIG", msg);
    apply_if_currently_armed(msg);
}

static void on_run_trace_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    const PilotApi *api;
    int safe_stop, locked, ready, running;

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    safe_stop = g_safe_stop;
    locked = g_safety_locked;
    ready = g_safety_ready;
    running = g_trace_running;
    if (!safe_stop && !locked && ready && !running && api && api->cp_mem && api->cp_mem->read) {
        g_trace_running = 1;
    } else {
        pthread_mutex_unlock(&g_state_lock);
        if (safe_stop) ui_toast("PreCap S3: SAFE_STOP active", 3000u);
        else if (locked) ui_toast("PreCap S3: REFUSED (Safety Lock)", 3000u);
        else if (!ready) ui_toast("PreCap S3: Still initializing...", 2500u);
        else if (running) ui_toast("PreCap S3: Trace already running", 2500u);
        else ui_toast("PreCap S3: CP read unavailable", 3000u);
        return;
    }
    pthread_mutex_unlock(&g_state_lock);

#ifdef STAGE3_HOST_TEST
    (void)trace_thread_entry(NULL);
#else
    pthread_t tid;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_trace_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        log_event("ERROR", "TRACE_THREAD_FAIL", "pthread_attr_init failed");
        return;
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, trace_thread_entry, NULL);
    (void)pthread_attr_destroy(&attr);
    if (rc != 0) {
        pthread_mutex_lock(&g_state_lock);
        g_trace_running = 0;
        pthread_mutex_unlock(&g_state_lock);
        log_event("ERROR", "TRACE_THREAD_FAIL", "pthread_create failed");
    }
#endif
}

static void on_show_status_action(PilotUiOption *opt, void *user)
{
    (void)opt;
    (void)user;
    const PilotApi *api;
    uint32_t ap_m, cp_m;
    int locked, ready, armed;
    uint8_t gf[4] = { 0, 0, 0, 0 };

    pthread_mutex_lock(&g_state_lock);
    api = g_api;
    ap_m = g_ap_matched;
    cp_m = g_cp_matched;
    locked = g_safety_locked;
    ready = g_safety_ready;
    armed = g_precap_armed;
    pthread_mutex_unlock(&g_state_lock);

    if (api && api->cp_mem && api->cp_mem->read)
        (void)api->cp_mem->read(CP_VA_G_F0, gf, sizeof(gf));

    char toast[156];
    snprintf(toast, sizeof(toast),
             "S3 %s %s AP:%u/9 CP:%u/5 G=%02x%02x%02x%02x",
             locked ? "LOCK" : (ready ? "OK" : "INIT"),
             armed ? "ON" : "OFF",
             (unsigned)ap_m, (unsigned)cp_m,
             gf[0], gf[1], gf[2], gf[3]);
    log_event("INFO", "STATUS_CHECK", toast);
    ui_toast(toast, 4000u);
}

static PilotUiOption g_menu_options[6] = {
    {
        .label = "Pre-Capture",
        .kind = PILOT_UI_OPT_BOOL,
        .value = 0, /* ALWAYS OFF at boot */
        .choices = NULL,
        .choice_count = 0,
        .action_text = NULL,
        .on_change = on_precap_toggle,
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
        .label = "Run 45s PreCap Trace",
        .kind = PILOT_UI_OPT_ACTION,
        .value = 0,
        .choices = NULL,
        .choice_count = 0,
        .action_text = "Start (RO)",
        .on_change = on_run_trace_action,
        .user = NULL,
    },
    {
        .label = "Show Live Status",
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

    if (api->file && api->file->read) {
        char ks[16];
        memset(ks, 0, sizeof(ks));
        if (api->file->read(api->file, KILL_SWITCH_FILE, ks, sizeof(ks) - 1u) == PILOT_STATUS_OK) {
            pthread_mutex_lock(&g_state_lock);
            g_safe_stop = 1;
            g_safety_locked = 1;
            pthread_mutex_unlock(&g_state_lock);
            log_event("WARN", "SAFE_STOP_ACTIVE", "SAFE_STOP file present; module dormant (0 writes)");
            ui_toast("PreCap S3: SAFE_STOP (dormant)", 3500u);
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
    g_precap_armed = 0;
    g_trace_running = 0;
    g_ui_registered = 0;
    g_log_lines = 0;
    g_err_count = 0;
    memset(g_last_gf, 0, sizeof(g_last_gf));
    pthread_mutex_unlock(&g_state_lock);

    if (api->file && api->file->write) {
        char hdr[160];
        snprintf(hdr, sizeof(hdr), "=== A6700 Pre-Capture Stage-3 Log (%s) ===\n", STAGE3_VERSION);
        (void)api->file->write(api->file, LOG_FILE_NAME, hdr);
    }

    if (api->log && api->log->print)
        (void)api->log->print("PRECAP_STAGE3_INIT v3.0.0 boot_armed=0");

    {
        char env[160];
        snprintf(env, sizeof(env), "pilot_ver=%s abi=%u flags=0x%08x",
                 api->version_string ? api->version_string : "null",
                 (unsigned)api->abi_version,
                 (unsigned)api->feature_flags);
        log_event("INFO", "INIT", env);
    }

    cfg_load_or_default(api);

    pthread_mutex_lock(&g_state_lock);
    g_menu_options[0].value = 0; /* Boot-default OFF */
    g_menu_options[1].value = g_cfg.limit_mode_idx;
    g_menu_options[2].value = g_cfg.pre_time_idx;
    g_menu_options[3].value = g_cfg.trigger_idx;
    pthread_mutex_unlock(&g_state_lock);

    PilotStatus ui_rc = ui_register(MODULE_UI_NAME, g_menu_options,
                                    sizeof(g_menu_options) / sizeof(g_menu_options[0]));
    if (ui_rc == PILOT_STATUS_OK) {
        pthread_mutex_lock(&g_state_lock);
        g_ui_registered = 1;
        pthread_mutex_unlock(&g_state_lock);
        log_event("INFO", "UI_REGISTERED", "6 options registered with pilot_menu_ui.so");
    } else {
        char umsg[96];
        snprintf(umsg, sizeof(umsg), "pilot_menu_ui absent/unavailable rc=%d (degraded OK)", (int)ui_rc);
        log_event("WARN", "UI_NOT_LOADED", umsg);
    }

#ifdef STAGE3_HOST_TEST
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

#ifdef STAGE3_HOST_TEST
void stage3_test_reset(void)
{
    pthread_mutex_lock(&g_state_lock);
    g_api = NULL;
    g_started = 0;
    g_safe_stop = 0;
    g_safety_ready = 0;
    g_safety_locked = 0;
    g_precap_armed = 0;
    g_trace_running = 0;
    g_ui_registered = 0;
    g_appfw_base = 0;
    g_ap_matched = 0;
    g_cp_matched = 0;
    g_log_lines = 0;
    g_err_count = 0;
    memset(g_last_gf, 0, sizeof(g_last_gf));
    cfg_set_defaults(&g_cfg);
    g_menu_options[0].value = 0;
    pthread_mutex_unlock(&g_state_lock);
}
int stage3_test_is_ready(void) { return g_safety_ready; }
int stage3_test_is_locked(void) { return g_safety_locked; }
int stage3_test_is_armed(void) { return g_precap_armed; }
PilotUiOption *stage3_test_get_options(size_t *n) { if (n) *n = 6u; return g_menu_options; }
#endif

/*
 * A6700 Pre-Capture Stage-1 Read-Only Diagnostic Module (Pilot ABI 2)
 *
 * SAFETY CONTRACT:
 *   - 100% READ-ONLY on camera AP & CP memory (NEVER calls memory_patch,
 *     cp_mem->write, cp_mem->patch, or writes to any firmware address).
 *   - 0 flash modifications. Removing the SD card (or placing /pilot/disable)
 *     and cold-booting restores the camera to a completely unmodified RAM state.
 *   - Non-blocking pilot_module_init(): spawns a single detached worker thread
 *     that sleeps 2s for camera boot to settle, verifies AP/CP anchors, checks
 *     candidate zero-caves and Pilot CP UIPC v4 status, and samples live CP
 *     timeshift/RAW-pool registers for 30s (change-driven logging only).
 *   - Writes human- and machine-readable report to:
 *       /pilot/modules/pilot_precapture_probe/probe_report.txt
 */

#define _GNU_SOURCE
#include "../../include/pilot.h"

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PROBE_VERSION "stage1-ro-probe-v1.0.0"
#define SAMPLE_COUNT  120u   /* 120 * 250ms = 30 seconds */
#define SAMPLE_MS     250u

/* --- A6700 2.00 AP anchors (appFw.so VA relative to base) --- */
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

/* AP .bss model addresses (relative to appFw.so base, inside PT_LOAD[1]) */
#define AP_BSS_TIME_SHIFT      0x08D37250u /* 4B val + 12B shadow */
#define AP_BSS_PRE_SECONDS     0x08D37260u /* 4B val + 12B shadow */
#define AP_BSS_START_TRIGGER   0x08D37284u /* 4B val + 12B shadow */
#define AP_BSS_PROHIBITED      0x08D9BCF0u /* 4B val + 12B shadow */

/* --- A6700 2.00 CP anchors (absolute CP VA) --- */
struct cp_anchor {
    const char *name;
    uint64_t va;
    uint8_t stock[8];
};

static const struct cp_anchor kCpAnchors[] = {
    { "pid_4172",          0x008BF4B0ull, { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 } },
    { "pid_4173",          0x008BF4B4ull, { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf } },
    { "ts_dispatch",       0x0046E808ull, { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 } },
    { "kind2_prod",        0x0046A0EEull, { 0x95,0xf8,0x37,0x0d,0x00,0x28,0x46,0xf2 } },
    { "prune_hook",        0x00AF5968ull, { 0x79,0xf5,0xe8,0xb0,0xf0,0xb5,0x03,0xaf } },
    { "uipc_v4_hook_site", 0x004A7E52ull, { 0x30,0x78,0x18,0xb1,0x05,0x28,0x0a,0xd0 } },
    { "uipc_v4_slot",      0x00C12D68ull, { 0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00 } },
};

/* Pilot UIPC v4 patched hook bytes at 0x004A7E52 (first 4 bytes) */
static const uint8_t kCpUipcV4HookPatched[4] = { 0x6a, 0xf3, 0x89, 0xb7 };

/* Candidate zero-reference caves to verify live zero status */
struct cp_cave {
    const char *name;
    uint64_t va;
    size_t length;
};

static const struct cp_cave kCpCaves[] = {
    { "EXEC_C46F00_3K", 0x00C46F00ull, 3072u },
    { "EXEC_CE3000_4K", 0x00CE3000ull, 4096u },
    { "EXEC_CDD000_4K", 0x00CDD000ull, 4096u },
    { "DATA_11DC000_4K", 0x011DC000ull, 4096u },
    { "DATA_11EA000_4K", 0x011EA000ull, 4096u },
};

/* Live CP registers to sample during standby / half-press / Hi+ compressed RAW */
#define CP_VA_CTX_D30          0x01685078ull /* 16B: includes ctx[0xD37] at +7 (0x0168507F) */
#define CP_VA_G_F0             0x0199EF90ull /* 0x0199EEA0 + 0xF0: 4B (F0/F1/F2/F3) */
#define CP_VA_CTRL             0x0199176Cull /* 48B: TimeshiftQueueController */
#define CP_VA_TS_STATE         0x019917A4ull /* 12B: count(+0), enable(+4=17A8), frc(+8=17AC) */
#define CP_VA_RAW_POOL         0x0198AE98ull /* 0x0198AE7C + 0x1C: 12B (alloc, free, limit) */
#define CP_VA_READY_PROBE      0x0199ECBCull /* 16B: Pilot official CP-ready probe */

static pthread_mutex_t g_init_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_started = 0;
static const PilotApi *g_api = NULL;

static uint32_t rd_u32_le(const uint8_t *b, size_t off)
{
    return (uint32_t)b[off] |
           ((uint32_t)b[off + 1u] << 8) |
           ((uint32_t)b[off + 2u] << 16) |
           ((uint32_t)b[off + 3u] << 24);
}

static void sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static void emit_report(const PilotApi *api, const char *line)
{
    if (!api || !line)
        return;
    if (api->mlog && api->mlog->print)
        (void)api->mlog->print(api->mlog, line);
    if (api->file && api->file->append) {
        char with_nl[512];
        int n = snprintf(with_nl, sizeof(with_nl), "%s\n", line);
        if (n > 0)
            (void)api->file->append(api->file, "probe_report.txt", with_nl);
    }
}

static void emit_main_log(const PilotApi *api, const char *line)
{
    if (api && api->log && api->log->print && line)
        (void)api->log->print(line);
}

static void try_toast(const char *msg, uint32_t ms)
{
#ifndef PROBE_HOST_TEST
    typedef PilotStatus (*ui_text_show_fn)(const char *, uint32_t);
    union {
        void *obj;
        ui_text_show_fn fn;
    } sym;
    sym.obj = dlsym(RTLD_DEFAULT, "pilot_ui_text_show_v1");
    if (sym.obj)
        (void)sym.fn(msg, ms);
#else
    (void)msg;
    (void)ms;
#endif
}

static void fmt_hex(const uint8_t *buf, size_t len, char *out, size_t out_cap)
{
    static const char hex[] = "0123456789abcdef";
    size_t pos = 0;
    for (size_t i = 0; i < len && pos + 2u < out_cap; ++i) {
        out[pos++] = hex[(buf[i] >> 4) & 0xFu];
        out[pos++] = hex[buf[i] & 0xFu];
    }
    if (out_cap > 0)
        out[pos] = '\0';
}

#ifdef PROBE_HOST_TEST
extern uintptr_t probe_test_get_appfw_base(void);
static uintptr_t find_appfw_base(void)
{
    return probe_test_get_appfw_base();
}
#else
static int phdr_find_appfw_cb(struct dl_phdr_info *info, size_t size, void *opaque)
{
    (void)size;
    if (!info->dlpi_name || !strstr(info->dlpi_name, "appFw.so"))
        return 0;
    *(uintptr_t *)opaque = (uintptr_t)info->dlpi_addr;
    return 1;
}

static uintptr_t find_appfw_base(void)
{
    uintptr_t base = 0;
    (void)dl_iterate_phdr(phdr_find_appfw_cb, &base);
    return base;
}
#endif

static void probe_ap_section(const PilotApi *api)
{
    char line[384];
    uintptr_t base = find_appfw_base();
    snprintf(line, sizeof(line), "[AP] appFw_base=0x%llx", (unsigned long long)base);
    emit_report(api, line);

    if (!base || !(api->feature_flags & PILOT_FEATURE_APPFW_MEMORY) || !api->memory_read) {
        emit_report(api, "[AP] SKIP memory_read unavailable or appFw_base=0");
        return;
    }

    size_t matched = 0;
    const size_t total = sizeof(kApAnchors) / sizeof(kApAnchors[0]);
    for (size_t i = 0; i < total; ++i) {
        uint8_t got[8];
        memset(got, 0, sizeof(got));
        PilotStatus rc = api->memory_read(base + kApAnchors[i].offset, got, sizeof(got));
        int eq = (rc == PILOT_STATUS_OK && memcmp(got, kApAnchors[i].expected, sizeof(got)) == 0);
        if (eq)
            ++matched;
        char h_got[20], h_exp[20];
        fmt_hex(got, sizeof(got), h_got, sizeof(h_got));
        fmt_hex(kApAnchors[i].expected, sizeof(kApAnchors[i].expected), h_exp, sizeof(h_exp));
        snprintf(line, sizeof(line),
                 "[AP_ANCHOR] %-18s off=0x%08llx rc=%d match=%d got=%s exp=%s",
                 kApAnchors[i].name,
                 (unsigned long long)kApAnchors[i].offset,
                 (int)rc, eq, h_got, h_exp);
        emit_report(api, line);
    }

    snprintf(line, sizeof(line), "[AP_SUMMARY] matched=%zu/%zu", matched, total);
    emit_report(api, line);

    if (matched != total) {
        emit_report(api, "[AP_MODEL] SKIP due to anchor mismatch (firmware differs from 2.00 baseline)");
        return;
    }

    struct {
        const char *name;
        uintptr_t off;
    } models[] = {
        { "setting_time_shift(0x4AB)",   AP_BSS_TIME_SHIFT },
        { "pre_sooting_seconds(0x4AC)",  AP_BSS_PRE_SECONDS },
        { "start_trigger(0x4AD)",        AP_BSS_START_TRIGGER },
        { "timeshift_prohibited(0x1B3D)", AP_BSS_PROHIBITED },
    };

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); ++i) {
        uint8_t raw[16];
        memset(raw, 0, sizeof(raw));
        PilotStatus rc = api->memory_read(base + models[i].off, raw, sizeof(raw));
        if (rc == PILOT_STATUS_OK) {
            snprintf(line, sizeof(line),
                     "[AP_MODEL] %-28s val=%u shd0=0x%08x shd1=0x%08x shd2=0x%08x (avail_b8=%u)",
                     models[i].name,
                     rd_u32_le(raw, 0u),
                     rd_u32_le(raw, 4u),
                     rd_u32_le(raw, 8u),
                     rd_u32_le(raw, 12u),
                     (unsigned)raw[12u]);
        } else {
            snprintf(line, sizeof(line), "[AP_MODEL] %-28s read_rc=%d", models[i].name, (int)rc);
        }
        emit_report(api, line);
    }
}

static void probe_cp_section(const PilotApi *api)
{
    char line[384];
    if (!(api->feature_flags & PILOT_FEATURE_CP_MEMORY) || !api->cp_mem || !api->cp_mem->read) {
        emit_report(api, "[CP] SKIP cp_mem->read unavailable");
        return;
    }

    /* Wait for CP to be ready (up to 15s, 100ms step) */
    int cp_ready = 0;
    PilotStatus last_rc = PILOT_STATUS_IO;
    for (uint32_t t = 0; t < 150u; ++t) {
        uint8_t probe[16];
        memset(probe, 0, sizeof(probe));
        last_rc = api->cp_mem->read(CP_VA_READY_PROBE, probe, sizeof(probe));
        if (last_rc == PILOT_STATUS_OK && (probe[0] | probe[1] | probe[2] | probe[3]) != 0u) {
            cp_ready = 1;
            break;
        }
        sleep_ms(100u);
    }
    snprintf(line, sizeof(line), "[CP_READY] ready=%d last_rc=%d", cp_ready, (int)last_rc);
    emit_report(api, line);
    if (!cp_ready)
        return;

    /* 1. Verify CP anchors & detect UIPC v4 installation */
    size_t core_matched = 0;
    int uipc_v4_installed = 0;
    for (size_t i = 0; i < sizeof(kCpAnchors) / sizeof(kCpAnchors[0]); ++i) {
        uint8_t got[8];
        memset(got, 0, sizeof(got));
        PilotStatus rc = api->cp_mem->read(kCpAnchors[i].va, got, sizeof(got));
        int stock_eq = (rc == PILOT_STATUS_OK && memcmp(got, kCpAnchors[i].stock, sizeof(got)) == 0);
        if (i < 5u && stock_eq)
            ++core_matched;
        const char *tag = stock_eq ? "STOCK" : "DIFF";
        if (i == 5u && rc == PILOT_STATUS_OK && memcmp(got, kCpUipcV4HookPatched, 4u) == 0) {
            tag = "PILOT_UIPC_V4_HOOK";
            uipc_v4_installed |= 1;
        }
        if (i == 6u && rc == PILOT_STATUS_OK && !stock_eq) {
            tag = "PILOT_UIPC_V4_PRESENT";
            uipc_v4_installed |= 2;
        }
        char h_got[20], h_exp[20];
        fmt_hex(got, sizeof(got), h_got, sizeof(h_got));
        fmt_hex(kCpAnchors[i].stock, sizeof(kCpAnchors[i].stock), h_exp, sizeof(h_exp));
        snprintf(line, sizeof(line),
                 "[CP_ANCHOR] %-18s va=0x%08llx rc=%d state=%s got=%s stock=%s",
                 kCpAnchors[i].name,
                 (unsigned long long)kCpAnchors[i].va,
                 (int)rc, tag, h_got, h_exp);
        emit_report(api, line);
    }

    snprintf(line, sizeof(line),
             "[CP_SUMMARY] core_matched=%zu/5 uipc_v4_mask=%d (%s)",
             core_matched, uipc_v4_installed,
             (uipc_v4_installed == 3) ? "CP_UIPC_V4_READY" : "CP_UIPC_V4_NOT_INSTALLED");
    emit_report(api, line);

    /* 2. Check live zero status of candidate EXEC/DATA caves (100% read-only) */
    for (size_t i = 0; i < sizeof(kCpCaves) / sizeof(kCpCaves[0]); ++i) {
        uint8_t buf[512];
        size_t nonzero = 0;
        uint64_t first_nz = 0;
        PilotStatus rc = PILOT_STATUS_OK;
        for (size_t off = 0; off < kCpCaves[i].length; off += sizeof(buf)) {
            size_t chunk = kCpCaves[i].length - off;
            if (chunk > sizeof(buf))
                chunk = sizeof(buf);
            rc = api->cp_mem->read(kCpCaves[i].va + off, buf, chunk);
            if (rc != PILOT_STATUS_OK)
                break;
            for (size_t k = 0; k < chunk; ++k) {
                if (buf[k] != 0u) {
                    if (nonzero == 0u)
                        first_nz = kCpCaves[i].va + off + k;
                    ++nonzero;
                }
            }
        }
        snprintf(line, sizeof(line),
                 "[CP_CAVE] %-16s va=0x%08llx len=%zu rc=%d nonzero=%zu first_nz=0x%08llx",
                 kCpCaves[i].name,
                 (unsigned long long)kCpCaves[i].va,
                 kCpCaves[i].length,
                 (int)rc, nonzero, (unsigned long long)first_nz);
        emit_report(api, line);
    }

    /* 3. Live change-driven sampling (30 seconds) */
    emit_report(api, "[CP_SAMPLE] start 30s read-only sampling (please half-press & shoot electronic-shutter compressed RAW Hi+)");
    try_toast("PreCap Probe: ready (30s RO)", 3000u);

    uint8_t prev_ctx[16], prev_gf[4], prev_ts[12], prev_pool[12], prev_ctrl[48];
    int has_prev = 0;
    uint32_t changes = 0;
    uint32_t max_pool_used = 0;
    uint32_t pool_limit_seen = 0;

    for (uint32_t s = 0; s < SAMPLE_COUNT; ++s) {
        uint8_t ctx[16], gf[4], ts[12], pool[12], ctrl[48];
        memset(ctx, 0, sizeof(ctx));
        memset(gf, 0, sizeof(gf));
        memset(ts, 0, sizeof(ts));
        memset(pool, 0, sizeof(pool));
        memset(ctrl, 0, sizeof(ctrl));

        PilotStatus r1 = api->cp_mem->read(CP_VA_CTX_D30, ctx, sizeof(ctx));
        PilotStatus r2 = api->cp_mem->read(CP_VA_G_F0, gf, sizeof(gf));
        PilotStatus r3 = api->cp_mem->read(CP_VA_TS_STATE, ts, sizeof(ts));
        PilotStatus r4 = api->cp_mem->read(CP_VA_RAW_POOL, pool, sizeof(pool));
        PilotStatus r5 = api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl));

        if (r1 == PILOT_STATUS_OK && r2 == PILOT_STATUS_OK &&
            r3 == PILOT_STATUS_OK && r4 == PILOT_STATUS_OK && r5 == PILOT_STATUS_OK) {
            uint32_t p_alloc = rd_u32_le(pool, 0u);
            uint32_t p_free  = rd_u32_le(pool, 4u);
            uint32_t p_lim   = rd_u32_le(pool, 8u);
            uint32_t p_used  = p_alloc - p_free;
            if (p_used < 0x10000u && p_used > max_pool_used)
                max_pool_used = p_used;
            if (p_lim != 0u)
                pool_limit_seen = p_lim;

            int changed = !has_prev ||
                          memcmp(ctx, prev_ctx, sizeof(ctx)) != 0 ||
                          memcmp(gf, prev_gf, sizeof(gf)) != 0 ||
                          memcmp(ts, prev_ts, sizeof(ts)) != 0 ||
                          memcmp(pool, prev_pool, sizeof(pool)) != 0 ||
                          memcmp(ctrl, prev_ctrl, sizeof(ctrl)) != 0;

            if (changed) {
                ++changes;
                char h_ctx[36];
                fmt_hex(ctx, sizeof(ctx), h_ctx, sizeof(h_ctx));
                snprintf(line, sizeof(line),
                         "[CP_T=%05ums] ctxD37=0x%02x ctxD30=%s G_F0..F3=%02x%02x%02x%02x "
                         "ts_en=%u ts_cnt=%u ts_frc=0x%08x ctrl_st=%u ctrl_q=%u ctrl_mode=%u ctrl_lim=%u "
                         "pool=%u/%u(lim=%u)",
                         (unsigned)(s * SAMPLE_MS),
                         (unsigned)ctx[7],
                         h_ctx,
                         (unsigned)gf[0], (unsigned)gf[1], (unsigned)gf[2], (unsigned)gf[3],
                         (unsigned)ts[4], rd_u32_le(ts, 0u), rd_u32_le(ts, 8u),
                         rd_u32_le(ctrl, 0x1Cu), rd_u32_le(ctrl, 0x0Cu),
                         rd_u32_le(ctrl, 0x14u), rd_u32_le(ctrl, 0x18u),
                         p_alloc, p_free, p_lim);
                emit_report(api, line);

                memcpy(prev_ctx, ctx, sizeof(ctx));
                memcpy(prev_gf, gf, sizeof(gf));
                memcpy(prev_ts, ts, sizeof(ts));
                memcpy(prev_pool, pool, sizeof(pool));
                memcpy(prev_ctrl, ctrl, sizeof(ctrl));
                has_prev = 1;
            }
        } else if (s == 0u) {
            snprintf(line, sizeof(line), "[CP_SAMPLE_ERR] rc=%d,%d,%d,%d,%d",
                     (int)r1, (int)r2, (int)r3, (int)r4, (int)r5);
            emit_report(api, line);
            break;
        }
#ifndef PROBE_HOST_TEST
        sleep_ms(SAMPLE_MS);
#endif
    }

    snprintf(line, sizeof(line),
             "[CP_SAMPLE_DONE] samples=%u changes=%u max_pool_used=%u pool_limit=%u",
             (unsigned)SAMPLE_COUNT, (unsigned)changes,
             (unsigned)max_pool_used, (unsigned)pool_limit_seen);
    emit_report(api, line);
    try_toast("PreCap Probe: done (safe)", 3000u);
}

static void *probe_worker(void *unused)
{
    (void)unused;
    const PilotApi *api = g_api;
    char line[256];
    char utc[64];
    utc[0] = '\0';

#ifndef PROBE_HOST_TEST
    sleep_ms(2000u);
#endif

    if (api->time_utc)
        (void)api->time_utc(utc, sizeof(utc));

    if (api->file && api->file->write) {
        snprintf(line, sizeof(line),
                 "=== A6700 Pre-Capture Stage-1 RO Probe (%s) ===\n",
                 PROBE_VERSION);
        (void)api->file->write(api->file, "probe_report.txt", line);
    }

    snprintf(line, sizeof(line),
             "[ENV] utc=%s pilot_ver=%s abi=%u struct_size=%u flags=0x%08x",
             utc[0] ? utc : "unknown",
             api->version_string ? api->version_string : "null",
             (unsigned)api->abi_version,
             (unsigned)api->struct_size,
             (unsigned)api->feature_flags);
    emit_report(api, line);

#ifndef PROBE_HOST_TEST
    int has_menu_ui = (dlsym(RTLD_DEFAULT, "pilot_ui_register_options_v1") != NULL);
    int has_toast   = (dlsym(RTLD_DEFAULT, "pilot_ui_text_show_v1") != NULL);
#else
    int has_menu_ui = 0;
    int has_toast   = 0;
#endif
    snprintf(line, sizeof(line),
             "[ENV_UI] pilot_menu_ui=%d pilot_toast=%d",
             has_menu_ui, has_toast);
    emit_report(api, line);

    probe_ap_section(api);
    probe_cp_section(api);

    emit_report(api, "[END] Stage-1 RO probe finished cleanly (0 bytes written to AP/CP RAM or flash).");
    emit_main_log(api, "PRECAP_PROBE_DONE status=ok writes=0");
    return NULL;
}

__attribute__((visibility("default")))
PilotStatus pilot_module_init(const PilotApi *api)
{
    if (!api || api->abi_version != PILOT_ABI_VERSION || api->struct_size < sizeof(PilotApi))
        return PILOT_STATUS_UNSUPPORTED;

    pthread_mutex_lock(&g_init_lock);
    if (g_started) {
        pthread_mutex_unlock(&g_init_lock);
        return PILOT_STATUS_OK;
    }
    g_api = api;
    g_started = 1;
    pthread_mutex_unlock(&g_init_lock);

    emit_main_log(api, "PRECAP_PROBE_INIT stage1_ro_v1.0.0 starting_worker");

#ifdef PROBE_HOST_TEST
    probe_worker(NULL);
    return PILOT_STATUS_OK;
#else
    pthread_t tid;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return PILOT_STATUS_SYSTEM;
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int rc = pthread_create(&tid, &attr, probe_worker, NULL);
    (void)pthread_attr_destroy(&attr);
    return (rc == 0) ? PILOT_STATUS_OK : PILOT_STATUS_SYSTEM;
#endif
}

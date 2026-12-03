#include "../../include/pilot.h"
#include "../../include/pilot_ui.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern PilotStatus pilot_module_init(const PilotApi *api);
extern void stage2_test_reset(void);
extern int stage2_test_is_ready(void);
extern int stage2_test_is_locked(void);
extern int stage2_test_is_safe_stop(void);
extern int stage2_test_is_ui_registered(void);
extern PilotUiOption *stage2_test_get_options(size_t *n);

/* --- Mock state --- */
static uint8_t g_mock_ap_corrupt = 0;
static uint8_t g_mock_cp_corrupt = 0;
static int g_mock_cp_fail_reads = 0;
static int g_mock_ui_available = 1;
static int g_mock_safe_stop = 0;
static uint32_t g_mock_writes = 0;
static uint32_t g_mock_diag_tick = 0;

static char g_mock_cfg[512];
static char g_mock_log[131072];
static char g_mock_diag[131072];
static char g_last_toast[256];

static void reset_mocks(void)
{
    g_mock_ap_corrupt = 0;
    g_mock_cp_corrupt = 0;
    g_mock_cp_fail_reads = 0;
    g_mock_ui_available = 1;
    g_mock_safe_stop = 0;
    g_mock_writes = 0;
    g_mock_diag_tick = 0;
    g_mock_cfg[0] = '\0';
    g_mock_log[0] = '\0';
    g_mock_diag[0] = '\0';
    g_last_toast[0] = '\0';
}

uintptr_t host_test_find_appfw_base(void)
{
    return (uintptr_t)0x7f6a1e2000ull;
}

PilotStatus host_test_ui_show_text(const char *text, uint32_t duration_ms)
{
    (void)duration_ms;
    if (!g_mock_ui_available)
        return PILOT_STATUS_NOT_FOUND;
    snprintf(g_last_toast, sizeof(g_last_toast), "%s", text ? text : "");
    return PILOT_STATUS_OK;
}

PilotStatus host_test_ui_register_options(const char *module_name,
                                          PilotUiOption *options,
                                          size_t option_count)
{
    (void)module_name;
    (void)options;
    (void)option_count;
    return g_mock_ui_available ? PILOT_STATUS_OK : PILOT_STATUS_NOT_FOUND;
}

static PilotStatus mock_time_utc(char *buf, size_t cap)
{
    snprintf(buf, cap, "2026-11-27T14:00:00Z");
    return PILOT_STATUS_OK;
}

static PilotStatus mock_mem_read(uintptr_t addr, void *out, size_t len)
{
    static const struct { uintptr_t off; uint8_t b[8]; } kAp[] = {
        { 0x034EA330u, { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 } },
        { 0x034EA338u, { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 } },
        { 0x034F2360u, { 0xfd,0x7b,0xb6,0xa9,0xfd,0x03,0x00,0x91 } },
        { 0x03137990u, { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 } },
        { 0x0313759Cu, { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 } },
        { 0x02F7653Cu, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
        { 0x02F76564u, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
        { 0x02F7658Cu, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
        { 0x02F979E0u, { 0x40,0xec,0x02,0xf0,0x00,0x60,0x3e,0x91 } },
    };
    uintptr_t off = addr - host_test_find_appfw_base();
    memset(out, 0, len);
    for (size_t i = 0; i < sizeof(kAp) / sizeof(kAp[0]); ++i) {
        if (off == kAp[i].off && len == 8u) {
            memcpy(out, kAp[i].b, 8u);
            if (g_mock_ap_corrupt && i == 0)
                ((uint8_t *)out)[0] ^= 0xFFu;
            return PILOT_STATUS_OK;
        }
    }
    if (off == 0x08D37250u && len == 16u) { ((uint8_t *)out)[0] = 1; ((uint8_t *)out)[12] = 1; return PILOT_STATUS_OK; }
    if (off == 0x08D37260u && len == 16u) { ((uint8_t *)out)[0] = 14; return PILOT_STATUS_OK; }
    if (off == 0x08D37284u && len == 16u) { return PILOT_STATUS_OK; }
    if (off == 0x08D9BCF0u && len == 16u) { return PILOT_STATUS_OK; }
    return PILOT_STATUS_RANGE;
}

static PilotStatus mock_mem_patch(uintptr_t a, const void *e, const void *r, size_t l)
{
    (void)a; (void)e; (void)r; (void)l;
    ++g_mock_writes;
    return PILOT_STATUS_UNSUPPORTED;
}

static PilotStatus mock_cp_read(uint64_t va, void *out, size_t len)
{
    static const struct { uint64_t va; uint8_t b[8]; } kCp[] = {
        { 0x008BF4B0ull, { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 } },
        { 0x008BF4B4ull, { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf } },
        { 0x0046E808ull, { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 } },
        { 0x0046A0EEull, { 0x95,0xf8,0x37,0x0d,0x00,0x28,0x46,0xf2 } },
        { 0x00AF5968ull, { 0x79,0xf5,0xe8,0xb0,0xf0,0xb5,0x03,0xaf } },
    };
    memset(out, 0, len);
    if (g_mock_cp_fail_reads && va >= 0x01600000ull)
        return PILOT_STATUS_IO;

    for (size_t i = 0; i < sizeof(kCp) / sizeof(kCp[0]); ++i) {
        if (va == kCp[i].va && len == 8u) {
            memcpy(out, kCp[i].b, 8u);
            if (g_mock_cp_corrupt && i == 2)
                ((uint8_t *)out)[0] ^= 0xFFu;
            return PILOT_STATUS_OK;
        }
    }
    if (va == 0x0199ECBCull)
        return PILOT_STATUS_OK;
    if (va >= 0x011F0000ull && va < 0x01218000ull) {
        /* Make first 4 blocks non-zero and remaining 36 blocks all-zero */
        if (va < 0x011F4000ull)
            ((uint8_t *)out)[0] = 0x5Au;
        return PILOT_STATUS_OK;
    }
    if (va == 0x016844A0ull && len == 4u) {
        uint32_t m = (g_mock_diag_tick >= 10u && g_mock_diag_tick < 30u) ? 0x21u : 0x0u;
        memcpy(out, &m, 4u);
        return PILOT_STATUS_OK;
    }
    if (va == 0x0198AE7Cull && len == 56u) {
        uint32_t alloc = 0, lim = 24, ref = 0;
        if (g_mock_diag_tick >= 10u && g_mock_diag_tick < 20u) {
            alloc = (g_mock_diag_tick - 9u) * 2u;
            ref = g_mock_diag_tick - 9u;
        } else if (g_mock_diag_tick >= 20u && g_mock_diag_tick < 30u) {
            alloc = 20u;
            ref = 30u - g_mock_diag_tick;
        } else if (g_mock_diag_tick >= 30u) {
            alloc = 20u;
            ref = 0u;
        }
        memcpy((uint8_t *)out + 0x1Cu, &alloc, 4u);
        memcpy((uint8_t *)out + 0x24u, &lim, 4u);
        memcpy((uint8_t *)out + 0x2Cu, &ref, 4u);
        ++g_mock_diag_tick;
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_OK;
}

static PilotStatus mock_cp_write(uint64_t a, const void *in, size_t l)
{
    (void)a; (void)in; (void)l;
    ++g_mock_writes;
    return PILOT_STATUS_UNSUPPORTED;
}

static PilotStatus mock_cp_patch(uint64_t a, const void *e, const void *r, size_t l)
{
    (void)a; (void)e; (void)r; (void)l;
    ++g_mock_writes;
    return PILOT_STATUS_UNSUPPORTED;
}

static PilotStatus mock_file_read(const PilotFileApi *f, const char *name, char *buf, size_t cap)
{
    (void)f;
    if (strcmp(name, "SAFE_STOP") == 0)
        return g_mock_safe_stop ? PILOT_STATUS_OK : PILOT_STATUS_NOT_FOUND;
    if (strcmp(name, "config.json") == 0 && g_mock_cfg[0] != '\0') {
        snprintf(buf, cap, "%s", g_mock_cfg);
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_NOT_FOUND;
}

static PilotStatus mock_file_write(const PilotFileApi *f, const char *name, const char *text)
{
    (void)f;
    if (strcmp(name, "config.json") == 0) {
        snprintf(g_mock_cfg, sizeof(g_mock_cfg), "%s", text);
        return PILOT_STATUS_OK;
    }
    if (strcmp(name, "stage2_log.txt") == 0) {
        snprintf(g_mock_log, sizeof(g_mock_log), "%s", text);
        return PILOT_STATUS_OK;
    }
    if (strcmp(name, "diag_report.txt") == 0) {
        snprintf(g_mock_diag, sizeof(g_mock_diag), "%s", text);
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_OK;
}

static PilotStatus mock_file_append(const PilotFileApi *f, const char *name, const char *text)
{
    (void)f;
    char *dst = NULL;
    size_t cap = 0;
    if (strcmp(name, "stage2_log.txt") == 0) { dst = g_mock_log; cap = sizeof(g_mock_log); }
    else if (strcmp(name, "diag_report.txt") == 0) { dst = g_mock_diag; cap = sizeof(g_mock_diag); }
    else return PILOT_STATUS_OK;
    size_t cur = strlen(dst);
    size_t add = strlen(text);
    if (cur + add + 1u < cap)
        memcpy(dst + cur, text, add + 1u);
    return PILOT_STATUS_OK;
}

static PilotStatus mock_log_print(const char *msg) { (void)msg; return PILOT_STATUS_OK; }
static PilotStatus mock_mlog_print(const PilotModuleLogApi *m, const char *msg) { (void)m; (void)msg; return PILOT_STATUS_OK; }

static PilotApi make_api(void)
{
    static PilotFileApi fapi = {
        .struct_size = sizeof(PilotFileApi),
        .read = mock_file_read,
        .write = mock_file_write,
        .append = mock_file_append,
    };
    static PilotLogApi lapi = { .print = mock_log_print };
    static PilotModuleLogApi mlapi = { .print = mock_mlog_print };
    static PilotCpMemApi cpapi = {
        .struct_size = sizeof(PilotCpMemApi),
        .read = mock_cp_read,
        .write = mock_cp_write,
        .patch = mock_cp_patch,
    };
    PilotApi api;
    memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION;
    api.struct_size = sizeof(PilotApi);
    api.feature_flags = 0x3fu;
    api.time_utc = mock_time_utc;
    api.memory_read = mock_mem_read;
    api.memory_patch = mock_mem_patch;
    api.log = &lapi;
    api.mlog = &mlapi;
    api.file = &fapi;
    api.cp_mem = &cpapi;
    api.version_string = "Pilot v0.2.0";
    return api;
}

int main(void)
{
    PilotApi api = make_api();

    /* Test 1: Normal startup + UI registration + config round-trip + status check */
    reset_mocks();
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage2_test_is_ready() == 1);
    assert(stage2_test_is_locked() == 0);
    assert(stage2_test_is_ui_registered() == 1);
    assert(strstr(g_mock_log, "SELFTEST_PASS") != NULL);
    assert(strstr(g_mock_cfg, "\"pre_time_idx\": 3") != NULL);
    size_t nopts = 0;
    PilotUiOption *opts = stage2_test_get_options(&nopts);
    assert(nopts == 5u);
    opts[0].value = 5; /* 1.0s */
    opts[0].on_change(&opts[0], NULL);
    opts[1].value = 2; /* S1 + AF-ON */
    opts[1].on_change(&opts[1], NULL);
    assert(strstr(g_mock_cfg, "\"pre_time_idx\": 5") != NULL);
    assert(strstr(g_mock_cfg, "\"trigger_idx\": 2") != NULL);
    opts[4].on_change(&opts[4], NULL); /* status check */
    assert(strstr(g_last_toast, "S2 OK AP:9/9 CP:5/5") != NULL);
    assert(g_mock_writes == 0u);
    printf("[PASS] Test 1: Normal startup, UI options, config persistence, status check\n");

    /* Test 2: Valid config reload on next boot */
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(opts[0].value == 5);
    assert(opts[1].value == 2);
    assert(strstr(g_mock_log, "CFG_LOADED") != NULL);
    printf("[PASS] Test 2: Valid config reload across reboot\n");

    /* Test 3: Corrupted / out-of-range config fallback to safe defaults */
    reset_mocks();
    snprintf(g_mock_cfg, sizeof(g_mock_cfg), "{\"schema\":2,\"pre_time_idx\":99,\"trigger_idx\":-1,\"limit_mode_idx\":0}");
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(opts[0].value == 3);
    assert(opts[1].value == 0);
    assert(strstr(g_mock_log, "CFG_FALLBACK_DEFAULT") != NULL);
    printf("[PASS] Test 3: Corrupted config safe default fallback\n");

    /* Test 4: SAFE_STOP kill-switch halts startup and refuses diag */
    reset_mocks();
    g_mock_safe_stop = 1;
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage2_test_is_safe_stop() == 1);
    assert(stage2_test_is_locked() == 1);
    opts[3].on_change(&opts[3], NULL);
    assert(strstr(g_last_toast, "SAFE_STOP") != NULL);
    assert(g_mock_diag[0] == '\0');
    printf("[PASS] Test 4: SAFE_STOP kill-switch dormant enforcement\n");

    /* Test 5: AP anchor mismatch engages FAIL-CLOSED lock & refuses diag */
    reset_mocks();
    g_mock_ap_corrupt = 1;
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage2_test_is_ready() == 0);
    assert(stage2_test_is_locked() == 1);
    assert(strstr(g_mock_log, "SAFETY_LOCK_ENGAGED") != NULL);
    opts[3].on_change(&opts[3], NULL);
    assert(strstr(g_last_toast, "REFUSED") != NULL);
    assert(g_mock_diag[0] == '\0');
    printf("[PASS] Test 5: AP anchor mismatch Fail-Closed lock\n");

    /* Test 6: CP anchor mismatch engages FAIL-CLOSED lock */
    reset_mocks();
    g_mock_cp_corrupt = 1;
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage2_test_is_locked() == 1);
    assert(strstr(g_mock_log, "CP_ANCHOR_FAIL") != NULL);
    printf("[PASS] Test 6: CP anchor mismatch Fail-Closed lock\n");

    /* Test 7: Full 45s RO deep diag captures cap_mode, pool ramp+drain, zero caves, 0 writes */
    reset_mocks();
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts[3].on_change(&opts[3], NULL);
    assert(strstr(g_mock_diag, "best_run=0x011f4000(144KB)") != NULL);
    assert(strstr(g_mock_diag, "cap_modes=[0x0,0x21]") != NULL);
    assert(strstr(g_mock_diag, "peak_alloc=20 peak_ref=10 end_ref=0") != NULL);
    assert(strstr(g_mock_diag, "status=OK") != NULL);
    assert(strstr(g_mock_diag, "writes=0") != NULL);
    assert(g_mock_writes == 0u);
    printf("[PASS] Test 7: 45s CP deep diagnostic ramp+drain+caves (0 writes)\n");

    /* Test 8: Consecutive CP read errors trigger circuit breaker abort cleanly */
    reset_mocks();
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    g_mock_cp_fail_reads = 1;
    opts[3].on_change(&opts[3], NULL);
    assert(strstr(g_mock_diag, "status=ERR_ABORT") != NULL);
    assert(strstr(g_mock_log, "DIAG_ERR_ABORT") != NULL);
    assert(g_mock_writes == 0u);
    printf("[PASS] Test 8: Consecutive CP read errors circuit breaker abort\n");

    /* Test 9: Missing pilot_menu_ui.so graceful degradation */
    reset_mocks();
    g_mock_ui_available = 0;
    stage2_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage2_test_is_ready() == 1);
    assert(stage2_test_is_ui_registered() == 0);
    assert(strstr(g_mock_log, "UI_NOT_LOADED") != NULL);
    assert(g_mock_writes == 0u);
    printf("[PASS] Test 9: Graceful degradation when pilot_menu_ui.so absent\n");

    printf("STAGE2_HOST_TESTS_PASS (9/9, writes=0)\n");
    return 0;
}

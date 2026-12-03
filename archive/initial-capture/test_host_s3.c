#include "../../include/pilot.h"
#include "../../include/pilot_ui.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern PilotStatus pilot_module_init(const PilotApi *api);
extern void stage3_test_reset(void);
extern int stage3_test_is_ready(void);
extern int stage3_test_is_locked(void);
extern int stage3_test_is_armed(void);
extern PilotUiOption *stage3_test_get_options(size_t *n);

static uint8_t g_ap_corrupt = 0;
static uint8_t g_cp_corrupt = 0;
static int g_safe_stop = 0;
static int g_ui_avail = 1;
static int g_cp_busy = 0;
static int g_cp_fail_reads = 0;
static int g_cp_corrupt_readback = 0;
static uint32_t g_illegal_writes = 0;
static uint32_t g_gf_write_count = 0;
static uint8_t g_cp_gf[4] = { 0, 0, 0, 0 };
static uint32_t g_trace_tick = 0;

static char g_cfg[512];
static char g_log[131072];
static char g_trace[131072];
static char g_toast[256];

static void reset_mocks(void)
{
    g_ap_corrupt = 0;
    g_cp_corrupt = 0;
    g_safe_stop = 0;
    g_ui_avail = 1;
    g_cp_busy = 0;
    g_cp_fail_reads = 0;
    g_cp_corrupt_readback = 0;
    g_illegal_writes = 0;
    g_gf_write_count = 0;
    memset(g_cp_gf, 0, sizeof(g_cp_gf));
    g_trace_tick = 0;
    g_cfg[0] = '\0';
    g_log[0] = '\0';
    g_trace[0] = '\0';
    g_toast[0] = '\0';
}

uintptr_t host_test_find_appfw_base(void) { return (uintptr_t)0x7f6e01e000ull; }

PilotStatus host_test_ui_show_text(const char *text, uint32_t ms)
{
    (void)ms;
    if (!g_ui_avail) return PILOT_STATUS_NOT_FOUND;
    snprintf(g_toast, sizeof(g_toast), "%s", text ? text : "");
    return PILOT_STATUS_OK;
}

PilotStatus host_test_ui_register_options(const char *name, PilotUiOption *opts, size_t n)
{
    (void)name; (void)opts; (void)n;
    return g_ui_avail ? PILOT_STATUS_OK : PILOT_STATUS_NOT_FOUND;
}

static PilotStatus mock_time(char *b, size_t c) { snprintf(b, c, "2026-11-27T14:40:00Z"); return 0; }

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
            if (g_ap_corrupt && i == 1) ((uint8_t *)out)[0] ^= 0xFFu;
            return PILOT_STATUS_OK;
        }
    }
    return PILOT_STATUS_RANGE;
}

static PilotStatus mock_mem_patch(uintptr_t a, const void *e, const void *r, size_t l)
{
    (void)a; (void)e; (void)r; (void)l;
    ++g_illegal_writes;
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
    if (g_cp_fail_reads && va >= 0x01600000ull)
        return PILOT_STATUS_IO;
    for (size_t i = 0; i < sizeof(kCp) / sizeof(kCp[0]); ++i) {
        if (va == kCp[i].va && len == 8u) {
            memcpy(out, kCp[i].b, 8u);
            if (g_cp_corrupt && i == 4) ((uint8_t *)out)[0] ^= 0xFFu;
            return PILOT_STATUS_OK;
        }
    }
    if (va == 0x0199EF90ull && len == 4u) {
        memcpy(out, g_cp_gf, 4u);
        if (g_cp_corrupt_readback)
            ((uint8_t *)out)[0] ^= 0xFFu;
        return PILOT_STATUS_OK;
    }
    if (va == 0x0199176Cull && len == 48u) {
        uint32_t q = g_cp_busy ? 3u : 0u;
        uint32_t st = g_cp_busy ? 1u : 0u;
        if (g_trace_tick >= 5u && g_trace_tick < 20u) { q = 5u; st = 1u; }
        memcpy((uint8_t *)out + 0x0Cu, &q, 4u);
        memcpy((uint8_t *)out + 0x1Cu, &st, 4u);
        return PILOT_STATUS_OK;
    }
    if (va == 0x01685078ull && len == 16u) {
        if (g_trace_tick >= 5u && g_trace_tick < 20u && (g_cp_gf[0] & 0x10u))
            ((uint8_t *)out)[7] = 1u;
        return PILOT_STATUS_OK;
    }
    if (va == 0x019917A4ull && len == 12u) {
        if (g_trace_tick >= 12u && g_trace_tick < 20u)
            ((uint8_t *)out)[4] = 1u;
        return PILOT_STATUS_OK;
    }
    if (va == 0x0198AE7Cull && len == 56u) {
        uint32_t lim = 24u;
        uint32_t ref = (g_trace_tick >= 5u && g_trace_tick < 20u) ? 5u : 0u;
        memcpy((uint8_t *)out + 0x24u, &lim, 4u);
        memcpy((uint8_t *)out + 0x2Cu, &ref, 4u);
        ++g_trace_tick;
        return PILOT_STATUS_OK;
    }
    return PILOT_STATUS_OK;
}

static PilotStatus mock_cp_write(uint64_t va, const void *in, size_t len)
{
    /* Strictly verify ONLY 0x0199EF90 (4 bytes) is ever written! */
    if (va != 0x0199EF90ull || len != 4u) {
        ++g_illegal_writes;
        return PILOT_STATUS_RANGE;
    }
    memcpy(g_cp_gf, in, 4u);
    ++g_gf_write_count;
    return PILOT_STATUS_OK;
}

static PilotStatus mock_cp_patch(uint64_t a, const void *e, const void *r, size_t l)
{
    (void)a; (void)e; (void)r; (void)l;
    ++g_illegal_writes;
    return PILOT_STATUS_UNSUPPORTED;
}

static PilotStatus mock_fread(const PilotFileApi *f, const char *n, char *b, size_t c)
{
    (void)f;
    if (strcmp(n, "SAFE_STOP") == 0) return g_safe_stop ? PILOT_STATUS_OK : PILOT_STATUS_NOT_FOUND;
    if (strcmp(n, "config.json") == 0 && g_cfg[0]) { snprintf(b, c, "%s", g_cfg); return PILOT_STATUS_OK; }
    return PILOT_STATUS_NOT_FOUND;
}
static PilotStatus mock_fwrite(const PilotFileApi *f, const char *n, const char *t)
{
    (void)f;
    if (strcmp(n, "config.json") == 0) snprintf(g_cfg, sizeof(g_cfg), "%s", t);
    else if (strcmp(n, "stage3_log.txt") == 0) snprintf(g_log, sizeof(g_log), "%s", t);
    else if (strcmp(n, "precap_trace.txt") == 0) snprintf(g_trace, sizeof(g_trace), "%s", t);
    return PILOT_STATUS_OK;
}
static PilotStatus mock_fapp(const PilotFileApi *f, const char *n, const char *t)
{
    (void)f;
    char *dst = (strcmp(n, "stage3_log.txt") == 0) ? g_log : (strcmp(n, "precap_trace.txt") == 0 ? g_trace : NULL);
    if (!dst) return PILOT_STATUS_OK;
    size_t cur = strlen(dst), add = strlen(t);
    if (cur + add + 1u < 131072u) memcpy(dst + cur, t, add + 1u);
    return PILOT_STATUS_OK;
}
static PilotStatus mock_log(const char *m) { (void)m; return 0; }
static PilotStatus mock_mlog(const PilotModuleLogApi *m, const char *s) { (void)m; (void)s; return 0; }

static PilotApi make_api(void)
{
    static PilotFileApi fa = { sizeof(PilotFileApi), NULL, mock_fread, mock_fwrite, mock_fapp, NULL, NULL, NULL };
    static PilotLogApi la = { mock_log };
    static PilotModuleLogApi mla = { NULL, mock_mlog };
    static PilotCpMemApi cpa = { sizeof(PilotCpMemApi), 0, mock_cp_read, mock_cp_write, mock_cp_patch, NULL, NULL };
    PilotApi api;
    memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION; api.struct_size = sizeof(PilotApi); api.feature_flags = 0x3fu;
    api.time_utc = mock_time; api.memory_read = mock_mem_read; api.memory_patch = mock_mem_patch;
    api.log = &la; api.mlog = &mla; api.file = &fa; api.cp_mem = &cpa; api.version_string = "Pilot v0.2.0";
    return api;
}

int main(void)
{
    PilotApi api = make_api();
    size_t nopts = 0;

    /* Test 1: Boot-default OFF (strictly 0 CP writes on startup) */
    reset_mocks(); stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage3_test_is_ready() == 1);
    assert(stage3_test_is_armed() == 0);
    assert(g_gf_write_count == 0u);
    assert(g_illegal_writes == 0u);
    PilotUiOption *opts = stage3_test_get_options(&nopts);
    assert(nopts == 6u && opts[0].value == 0);
    printf("[PASS] Test 1: Boot-default OFF with 0 writes\n");

    /* Test 2: Toggle ON (Count Safe 5f + S1 -> 10 11 00 05), live update to Time 0.5s -> 10 11 01 32, toggle OFF -> 00 00 00 00 */
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage3_test_is_armed() == 1);
    assert(g_cp_gf[0] == 0x10u && g_cp_gf[1] == 0x11u && g_cp_gf[2] == 0x00u && g_cp_gf[3] == 5u);
    opts[1].value = 2; opts[1].on_change(&opts[1], NULL); /* Time (ms) */
    assert(g_cp_gf[0] == 0x10u && g_cp_gf[1] == 0x11u && g_cp_gf[2] == 0x01u && g_cp_gf[3] == 50u);
    opts[3].value = 2; opts[3].on_change(&opts[3], NULL); /* S1 + AF-ON */
    assert(g_cp_gf[1] == 0x41u);
    opts[0].value = 0; opts[0].on_change(&opts[0], NULL); /* OFF */
    assert(stage3_test_is_armed() == 0);
    assert(g_cp_gf[0] == 0 && g_cp_gf[1] == 0 && g_cp_gf[2] == 0 && g_cp_gf[3] == 0);
    assert(g_illegal_writes == 0u);
    printf("[PASS] Test 2: ON/live-update/OFF exact G+0xF0..0xF3 + readback verify\n");

    /* Test 3: Refuse toggle while controller busy (st!=0 || q!=0) */
    g_cp_busy = 1;
    uint32_t prev_writes = g_gf_write_count;
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage3_test_is_armed() == 0 && opts[0].value == 0);
    assert(g_gf_write_count == prev_writes);
    assert(strstr(g_toast, "Busy") != NULL);
    g_cp_busy = 0;
    printf("[PASS] Test 3: Refuses arming while CP controller busy\n");

    /* Test 4: Readback mismatch triggers immediate zero-rollback to OFF */
    g_cp_corrupt_readback = 1;
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage3_test_is_armed() == 0 && opts[0].value == 0);
    assert(g_cp_gf[0] == 0 && g_cp_gf[1] == 0 && g_cp_gf[2] == 0 && g_cp_gf[3] == 0);
    assert(strstr(g_log, "CP_WRITE_VERIFY_FAIL") != NULL);
    g_cp_corrupt_readback = 0;
    printf("[PASS] Test 4: Readback mismatch auto-rolls back to 00000000 & OFF\n");

    /* Test 5: AP anchor mismatch Fail-Closed blocks all writes */
    reset_mocks(); g_ap_corrupt = 1; stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage3_test_is_locked() == 1);
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage3_test_is_armed() == 0 && g_gf_write_count == 0u);
    printf("[PASS] Test 5: AP anchor mismatch Fail-Closed blocks CP writes\n");

    /* Test 6: CP anchor mismatch Fail-Closed blocks all writes */
    reset_mocks(); g_cp_corrupt = 1; stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage3_test_is_locked() == 1);
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage3_test_is_armed() == 0 && g_gf_write_count == 0u);
    printf("[PASS] Test 6: CP anchor mismatch Fail-Closed blocks CP writes\n");

    /* Test 7: SAFE_STOP kill-switch blocks all writes */
    reset_mocks(); g_safe_stop = 1; stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    assert(stage3_test_is_armed() == 0 && g_gf_write_count == 0u);
    printf("[PASS] Test 7: SAFE_STOP kill-switch blocks CP writes\n");

    /* Test 8: Armed 45s live trace captures saw_d37=1, saw_ts_en=1, peak_q=5, end_ref=0 */
    reset_mocks(); stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    opts[0].value = 1; opts[0].on_change(&opts[0], NULL);
    opts[4].on_change(&opts[4], NULL); /* Run 45s PreCap Trace */
    assert(strstr(g_trace, "saw_d37=1 saw_ts_en=1 peak_q=5 end_q=0 peak_ref=5 end_ref=0") != NULL);
    assert(strstr(g_trace, "status=OK") != NULL);
    assert(g_illegal_writes == 0u);
    printf("[PASS] Test 8: Armed 45s live trace captures d37/ts_en/q/ref lifecycle\n");

    /* Test 9: Consecutive CP read errors abort trace cleanly */
    reset_mocks(); stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    g_cp_fail_reads = 1;
    opts[4].on_change(&opts[4], NULL);
    assert(strstr(g_trace, "status=ERR_ABORT") != NULL);
    printf("[PASS] Test 9: Consecutive CP read errors circuit breaker abort\n");

    /* Test 10: Corrupted config fallback + missing UI graceful degradation */
    reset_mocks(); g_ui_avail = 0;
    snprintf(g_cfg, sizeof(g_cfg), "{\"schema\":3,\"pre_time_idx\":99,\"trigger_idx\":5,\"limit_mode_idx\":9}");
    stage3_test_reset();
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    assert(stage3_test_is_ready() == 1 && stage3_test_is_armed() == 0);
    assert(strstr(g_log, "CFG_FALLBACK_DEFAULT") != NULL);
    assert(strstr(g_log, "UI_NOT_LOADED") != NULL);
    assert(g_illegal_writes == 0u);
    printf("[PASS] Test 10: Corrupted config fallback & missing UI degradation\n");

    printf("STAGE3_HOST_TESTS_PASS (10/10, illegal_writes=0)\n");
    return 0;
}

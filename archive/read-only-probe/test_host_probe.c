#include "../../include/pilot.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Simulated AP and CP memory for host unit testing */
static uint8_t *g_fake_ap = NULL;
static uint8_t *g_fake_cp = NULL;
static int g_write_calls = 0;
static int g_cp_read_count = 0;
static char g_report_buf[65536];
static size_t g_report_len = 0;

uintptr_t probe_test_get_appfw_base(void)
{
    return 0x10000000ULL;
}

static PilotStatus fake_time_utc(char *buf, size_t cap)
{
    snprintf(buf, cap, "2026-11-26T14:00:00Z");
    return PILOT_STATUS_OK;
}

static PilotStatus fake_mem_read(uintptr_t addr, void *out, size_t len)
{
    uintptr_t base = probe_test_get_appfw_base();
    if (addr < base)
        return PILOT_STATUS_RANGE;
    uintptr_t off = addr - base;
    if (off + len > 0x09000000ULL)
        return PILOT_STATUS_RANGE;
    memcpy(out, g_fake_ap + off, len);
    return PILOT_STATUS_OK;
}

static PilotStatus fake_mem_patch(uintptr_t a, const void *e, const void *r, size_t l)
{
    (void)a; (void)e; (void)r; (void)l;
    g_write_calls++;
    return PILOT_STATUS_DISABLED;
}

static PilotStatus fake_cp_read(uint64_t va, void *out, size_t len)
{
    g_cp_read_count++;
    if (va < 0x00400000ULL || va + len > 0x01B00000ULL)
        return PILOT_STATUS_RANGE;
    /* Simulate a burst event mid-sampling */
    if (g_cp_read_count == 250) {
        uint32_t alloc = 4;
        memcpy(g_fake_cp + 0x0198AE98ULL, &alloc, 4);
    }
    memcpy(out, g_fake_cp + va, len);
    return PILOT_STATUS_OK;
}

static PilotStatus fake_cp_write(uint64_t a, const void *d, size_t l)
{
    (void)a; (void)d; (void)l;
    g_write_calls++;
    return PILOT_STATUS_DISABLED;
}

static PilotStatus fake_cp_patch(uint64_t a, const void *e, const void *r, size_t l)
{
    (void)a; (void)e; (void)r; (void)l;
    g_write_calls++;
    return PILOT_STATUS_DISABLED;
}

static PilotStatus fake_file_write(const PilotFileApi *f, const char *name, const char *text)
{
    (void)f; (void)name;
    size_t n = strlen(text);
    if (n >= sizeof(g_report_buf)) n = sizeof(g_report_buf) - 1;
    memcpy(g_report_buf, text, n);
    g_report_len = n;
    g_report_buf[g_report_len] = '\0';
    return PILOT_STATUS_OK;
}

static PilotStatus fake_file_append(const PilotFileApi *f, const char *name, const char *text)
{
    (void)f; (void)name;
    size_t n = strlen(text);
    if (g_report_len + n < sizeof(g_report_buf)) {
        memcpy(g_report_buf + g_report_len, text, n);
        g_report_len += n;
        g_report_buf[g_report_len] = '\0';
    }
    return PILOT_STATUS_OK;
}

static PilotStatus fake_log_print(const char *msg) { (void)msg; return PILOT_STATUS_OK; }
static PilotStatus fake_mlog_print(const PilotModuleLogApi *l, const char *msg) { (void)l; (void)msg; return PILOT_STATUS_OK; }

PilotStatus pilot_module_init(const PilotApi *api);

int main(void)
{
    g_fake_ap = calloc(1, 0x09000000ULL);
    g_fake_cp = calloc(1, 0x01B00000ULL);
    assert(g_fake_ap && g_fake_cp);

    /* Populate AP anchors */
    const uint8_t ap_0[] = { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 };
    const uint8_t ap_2[] = { 0xfd,0x7b,0xb6,0xa9,0xfd,0x03,0x00,0x91 };
    const uint8_t ap_3[] = { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 };
    const uint8_t ap_5[] = { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 };
    const uint8_t ap_8[] = { 0x40,0xec,0x02,0xf0,0x00,0x60,0x3e,0x91 };
    memcpy(g_fake_ap + 0x034EA330u, ap_0, 8);
    memcpy(g_fake_ap + 0x034EA338u, ap_0, 8);
    memcpy(g_fake_ap + 0x034F2360u, ap_2, 8);
    memcpy(g_fake_ap + 0x03137990u, ap_3, 8);
    memcpy(g_fake_ap + 0x0313759Cu, ap_3, 8);
    memcpy(g_fake_ap + 0x02F7653Cu, ap_5, 8);
    memcpy(g_fake_ap + 0x02F76564u, ap_5, 8);
    memcpy(g_fake_ap + 0x02F7658Cu, ap_5, 8);
    memcpy(g_fake_ap + 0x02F979E0u, ap_8, 8);
    uint32_t prohib = 1;
    memcpy(g_fake_ap + 0x08D9BCF0u, &prohib, 4);

    /* Populate CP anchors + ready marker + simulated UIPC v4 installed */
    g_fake_cp[0x0199ECBCu] = 0xD9;
    const uint8_t cp_0[] = { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 };
    const uint8_t cp_1[] = { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf };
    const uint8_t cp_2[] = { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 };
    const uint8_t cp_3[] = { 0x95,0xf8,0x37,0x0d,0x00,0x28,0x46,0xf2 };
    const uint8_t cp_4[] = { 0x79,0xf5,0xe8,0xb0,0xf0,0xb5,0x03,0xaf };
    const uint8_t cp_v4h[] = { 0x6a,0xf3,0x89,0xb7,0x05,0x28,0x0a,0xd0 };
    const uint8_t cp_v4s[] = { 0x30,0x78,0x7e,0x28,0x04,0xd0,0x08,0xb1 };
    memcpy(g_fake_cp + 0x008BF4B0u, cp_0, 8);
    memcpy(g_fake_cp + 0x008BF4B4u, cp_1, 8);
    memcpy(g_fake_cp + 0x0046E808u, cp_2, 8);
    memcpy(g_fake_cp + 0x0046A0EEu, cp_3, 8);
    memcpy(g_fake_cp + 0x00AF5968u, cp_4, 8);
    memcpy(g_fake_cp + 0x004A7E52u, cp_v4h, 8);
    memcpy(g_fake_cp + 0x00C12D68u, cp_v4s, 8);
    uint32_t lim = 60;
    memcpy(g_fake_cp + 0x0198AE98u + 8u, &lim, 4);

    PilotFileApi file_api = { sizeof(file_api), NULL, NULL, fake_file_write, fake_file_append, NULL, NULL, NULL };
    PilotLogApi log_api = { fake_log_print };
    PilotModuleLogApi mlog_api = { NULL, fake_mlog_print };
    PilotCpMemApi cp_api = { sizeof(cp_api), 0, fake_cp_read, fake_cp_write, fake_cp_patch, NULL, NULL };
    PilotApi api = {
        .abi_version = PILOT_ABI_VERSION,
        .struct_size = sizeof(PilotApi),
        .feature_flags = PILOT_FEATURE_LOG | PILOT_FEATURE_TIME_UTC | PILOT_FEATURE_APPFW_MEMORY |
                         PILOT_FEATURE_MODULE_FILES | PILOT_FEATURE_CP_MEMORY,
        .reserved = 0,
        .time_utc = fake_time_utc,
        .memory_read = fake_mem_read,
        .memory_patch = fake_mem_patch,
        .get_module_dir = NULL,
        .file = &file_api,
        .log = &log_api,
        .mlog = &mlog_api,
        .cp_mem = &cp_api,
        .version_string = "Pilot v0.2.0-test",
    };

    /* Negative test: wrong ABI version rejected */
    PilotApi bad_api = api;
    bad_api.abi_version = 1u;
    assert(pilot_module_init(&bad_api) == PILOT_STATUS_UNSUPPORTED);

    /* Positive test */
    assert(pilot_module_init(&api) == PILOT_STATUS_OK);
    /* Zero writes strictly enforced */
    assert(g_write_calls == 0);
    assert(strstr(g_report_buf, "[AP_SUMMARY] matched=9/9") != NULL);
    assert(strstr(g_report_buf, "[CP_SUMMARY] core_matched=5/5 uipc_v4_mask=3 (CP_UIPC_V4_READY)") != NULL);
    assert(strstr(g_report_buf, "[CP_CAVE] EXEC_C46F00_3K") != NULL);
    assert(strstr(g_report_buf, "max_pool_used=4 pool_limit=60") != NULL);
    assert(strstr(g_report_buf, "0 bytes written to AP/CP RAM or flash") != NULL);

    printf("HOST_UNIT_TEST_PASS (writes=%d)\n%s", g_write_calls, g_report_buf);
    free(g_fake_ap);
    free(g_fake_cp);
    return 0;
}

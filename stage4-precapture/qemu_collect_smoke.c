/* Real-kernel collect-window smoke for Stage 4 v5.3.3-cpwatch.
 *
 * The pre-field question is "does the window recorder actually sample the CP
 * counter cluster and emit it in a form the operator can read?"  The host suite
 * proves the logic, but it runs on the dev machine's libc with a mock; this runs
 * the shipped AArch64 .so on the Sony 4.9.337 kernel, with the real pthread
 * sampler, real file appends and real snprintf.
 *
 * It fabricates just enough of the camera:
 *   - a loaded object named appFw.so, so the module resolves a base
 *   - the AP anchor bytes and a handful of live AP values (shoot status, 0x011C)
 *   - the CP anchors, hook sites, UIPC windows, caves and the counter cluster
 * then drives "Collect Mode" through the module's own menu callback and flips
 * the values the way a pre-capture burst would.
 *
 * Nothing here is a camera-behaviour claim; it only checks the telemetry path.
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/reboot.h>

#include "pilot.h"
#include "pilot_ui.h"
#include "cp_hooks_a6700.h"

/* ------------------------------------------------------------------ */
/* AP side                                                             */
/* ------------------------------------------------------------------ */

static uintptr_t g_ap_base;

struct ap_anchor {
    uintptr_t off;
    uint8_t b[8];
};

static const struct ap_anchor kApAnchors[] = {
    { 0x034EA330u, { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 } },
    { 0x034EA338u, { 0x3f,0x00,0x00,0xb9,0xc0,0x03,0x5f,0xd6 } },
    { 0x034F2360u, { 0xfd,0x7b,0xb6,0xa9,0xfd,0x03,0x00,0x91 } },
    { 0x03137990u, { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 } },
    { 0x0313759Cu, { 0xfd,0x7b,0xb9,0xa9,0x41,0x3c,0x08,0x90 } },
    { 0x02F7653Cu, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
    { 0x02F76564u, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
    { 0x02F7658Cu, { 0x60,0xed,0x02,0x90,0x00,0x60,0x3e,0x91 } },
    { 0x02F979E0u, { 0x40,0xec,0x02,0xf0,0x00,0x60,0x3e,0x91 } },
    { 0x02F9A92Cu, { 0x01,0x10,0x99,0xd2,0x40,0xec,0x02,0x90 } },
};

/* Live AP values the recorder reads. 0x011C set/act live at their fallbacks
 * because the accessor stubs read as zero, so decode falls back. */
static uint32_t g_shoot_st;    /* 0x08D2D058, window trigger */
static uint32_t g_reg_set;     /* 0x08D2D3A4 */
static uint32_t g_reg_act;     /* 0x08D2D3A8 */
static uint32_t g_inh;         /* 0x0E2EF818, 1 byte */
static uint32_t g_mode = 2u;   /* 0x08D2E298 */

static uint8_t ap_byte(uintptr_t off)
{
    for (size_t i = 0; i < sizeof(kApAnchors) / sizeof(kApAnchors[0]); ++i) {
        if (off >= kApAnchors[i].off && off < kApAnchors[i].off + 8u)
            return kApAnchors[i].b[off - kApAnchors[i].off];
    }
    const struct { uintptr_t off; uint32_t value; } live[] = {
        { 0x08D2D058u, g_shoot_st },
        { 0x08D2D3A4u, g_reg_set },
        { 0x08D2D3A8u, g_reg_act },
        { 0x0E2EF818u, g_inh },
        { 0x08D2E298u, g_mode },
    };
    for (size_t i = 0; i < sizeof(live) / sizeof(live[0]); ++i) {
        if (off >= live[i].off && off < live[i].off + 4u)
            return (uint8_t)(live[i].value >> (8u * (unsigned)(off - live[i].off)));
    }
    return 0u;
}

static PilotStatus m_mread(uintptr_t address, void *out, size_t length)
{
    if (!out || g_ap_base == 0u || address < g_ap_base)
        return PILOT_STATUS_INVALID_ARGUMENT;
    const uintptr_t off = address - g_ap_base;
    for (size_t i = 0; i < length; ++i)
        ((uint8_t *)out)[i] = ap_byte(off + i);
    return PILOT_STATUS_OK;
}

static PilotStatus m_mpatch(uintptr_t address, const void *expected, const void *replacement,
                            size_t length)
{
    (void)address;
    (void)expected;
    (void)replacement;
    (void)length;
    /* Must stay 0: the module never patches appFw. */
    return PILOT_STATUS_UNSUPPORTED;
}

/* ------------------------------------------------------------------ */
/* CP side                                                             */
/* ------------------------------------------------------------------ */

static uint32_t g_cp_inf = 2u;   /* 0x01986610, the 0x1007 payload  */
static uint32_t g_cp_plan;       /* 0x01986614, planned frame count */
static uint32_t g_cp_18;         /* 0x01986618                      */
static uint32_t g_cp_1C;         /* 0x0198661C                      */

struct cp_word {
    uint64_t va;
    uint32_t *src;
};

static const struct cp_word kCpWords[] = {
    { 0x01986610ull, &g_cp_inf },
    { 0x01986614ull, &g_cp_plan },
    { 0x01986618ull, &g_cp_18 },
    { 0x0198661Cull, &g_cp_1C },
};

/* Writes are tracked, not honoured: the run never arms, so any write is a bug. */
static unsigned g_cp_writes, g_cp_patches;

static uint8_t cp_byte(uint64_t va)
{
    static const struct { uint64_t va; uint8_t b[8]; } auth[] = {
        { 0x008BF4B0ull, { 0x01,0x20,0x70,0x47,0x01,0x20,0x70,0x47 } },
        { 0x008BF4B4ull, { 0x01,0x20,0x70,0x47,0xf0,0xb5,0x03,0xaf } },
        { 0x0046E808ull, { 0xf0,0xb5,0x03,0xaf,0x2d,0xe9,0x00,0x07 } },
        { 0x0046A0EEull, { 0x95,0xf8,0x37,0x0d,0x00,0x28,0x46,0xf2 } },
        { 0x004A7E52ull, { 0x6a,0xf3,0x89,0xb7,0,0,0,0 } },
        { 0x00C12D68ull, { 0x30,0x78,0x7e,0x28,0x04,0xd0,0x08,0xb1 } },
    };
    for (size_t i = 0; i < sizeof(auth) / sizeof(auth[0]); ++i) {
        if (va >= auth[i].va && va < auth[i].va + 8u)
            return auth[i].b[va - auth[i].va];
    }
    /* Stock bytes of the three Stage-4 hook sites. */
    const uint64_t sites[3] = { CP_HOOK_RAW_PRESSURE_SITE, CP_HOOK_VDF_TOKEN_SITE,
                                CP_HOOK_PREQUEUE_SITE };
    const uint32_t stock[3] = { CP_HOOK_RAW_PRESSURE_STOCK, CP_HOOK_VDF_TOKEN_STOCK,
                                CP_HOOK_PREQUEUE_STOCK };
    for (size_t i = 0; i < 3u; ++i) {
        if (va >= sites[i] && va < sites[i] + 4u)
            return (uint8_t)(stock[i] >> (8u * (unsigned)(va - sites[i])));
    }
    /* Executable slot: stock bytes, so the boot self-test accepts it. */
    if (va >= CP_HOOKS_CODE_BASE && va < CP_HOOKS_CODE_BASE + CP_HOOKS_CODE_SIZE)
        return CP_HOOKS_STOCK_CAVE[va - CP_HOOKS_CODE_BASE];
    /* State cave: zero is "empty", which is an accepted state. */
    if (va >= CP_HOOKS_STATE_BASE && va < CP_HOOKS_STATE_BASE + 320u)
        return 0u;
    /* 0x1007 gate: stock `beq`. */
    if (va >= 0x0046B2F6ull && va < 0x0046B2F8ull)
        return (va == 0x0046B2F6ull) ? 0x32u : 0xD0u;
    for (size_t i = 0; i < sizeof(kCpWords) / sizeof(kCpWords[0]); ++i) {
        if (va >= kCpWords[i].va && va < kCpWords[i].va + 4u)
            return (uint8_t)(*kCpWords[i].src >> (8u * (unsigned)(va - kCpWords[i].va)));
    }
    return 0u;
}

static PilotStatus m_cpread(uint64_t va, void *out, size_t length)
{
    if (!out)
        return PILOT_STATUS_INVALID_ARGUMENT;
    for (size_t i = 0; i < length; ++i)
        ((uint8_t *)out)[i] = cp_byte(va + i);
    return PILOT_STATUS_OK;
}

static PilotStatus m_cpwrite(uint64_t va, const void *in, size_t length)
{
    (void)va;
    (void)in;
    (void)length;
    ++g_cp_writes;
    return PILOT_STATUS_UNSUPPORTED;
}

static PilotStatus m_cppatch(uint64_t va, const void *expected, const void *replacement,
                             size_t length)
{
    (void)va;
    (void)expected;
    (void)replacement;
    (void)length;
    ++g_cp_patches;
    return PILOT_STATUS_UNSUPPORTED;
}

/* ------------------------------------------------------------------ */
/* Files and logs                                                      */
/* ------------------------------------------------------------------ */

#define TRACE_CAP (192u * 1024u)
static char g_trace[TRACE_CAP];
static size_t g_trace_len;
static volatile int g_file_lock;
static void file_lock(void) { while (__sync_lock_test_and_set(&g_file_lock, 1)) { } }
static void file_unlock(void) { __sync_lock_release(&g_file_lock); }

static PilotStatus m_fread(const PilotFileApi *f, const char *name, char *buf, size_t cap)
{
    (void)f;
    if (strcmp(name, "precap_trace.txt") != 0)
        return PILOT_STATUS_NOT_FOUND;
    file_lock();
    size_t n = g_trace_len < cap - 1u ? g_trace_len : cap - 1u;
    memcpy(buf, g_trace, n);
    buf[n] = '\0';
    file_unlock();
    return PILOT_STATUS_OK;
}

static PilotStatus m_fwrite(const PilotFileApi *f, const char *name, const char *text)
{
    (void)f;
    if (strcmp(name, "precap_trace.txt") != 0)
        return PILOT_STATUS_OK;
    file_lock();
    g_trace_len = 0;
    size_t n = strlen(text);
    if (n >= TRACE_CAP)
        n = TRACE_CAP - 1u;
    memcpy(g_trace, text, n);
    g_trace[n] = '\0';
    g_trace_len = n;
    file_unlock();
    return PILOT_STATUS_OK;
}

static PilotStatus m_fappend(const PilotFileApi *f, const char *name, const char *text)
{
    (void)f;
    if (strcmp(name, "precap_trace.txt") != 0)
        return PILOT_STATUS_OK;
    file_lock();
    size_t n = strlen(text);
    if (g_trace_len + n + 1u < TRACE_CAP) {
        memcpy(g_trace + g_trace_len, text, n);
        g_trace_len += n;
        g_trace[g_trace_len] = '\0';
    }
    file_unlock();
    return PILOT_STATUS_OK;
}

static int g_saw_init, g_saw_ui, g_saw_lock;

static PilotStatus m_time(char *b, size_t c)
{
    snprintf(b, c, "2026-12-01T12:30:00Z");
    return PILOT_STATUS_OK;
}

static PilotStatus m_log(const char *s)
{
    printf("[MAIN_LOG] %s\n", s);
    if (strstr(s, "PRECAP_STAGE4_INIT"))
        g_saw_init = 1;
    return PILOT_STATUS_OK;
}

static PilotStatus m_mlog(const PilotModuleLogApi *m, const char *s)
{
    (void)m;
    printf("[MOD_LOG] %s\n", s);
    if (strstr(s, "UI_REGISTERED"))
        g_saw_ui = 1;
    if (strstr(s, "SAFETY_LOCK_ENGAGED"))
        g_saw_lock = 1;
    return PILOT_STATUS_OK;
}

/* ------------------------------------------------------------------ */

static int appfw_cb(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    if (info->dlpi_name && strstr(info->dlpi_name, "appFw.so")) {
        *(uintptr_t *)data = (uintptr_t)info->dlpi_addr;
        return 1;
    }
    return 0;
}

static int fail(const char *why)
{
    printf("COLLECT_SMOKE_FAIL: %s\n", why);
    fflush(stdout);
    reboot(RB_POWER_OFF);
    for (;;)
        pause();
    return 1;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);

    /* A loaded object whose name matches what the module looks for.  It only
     * needs to exist so dl_iterate_phdr reports a base. */
    if (!dlopen("/lib/appFw.so", RTLD_NOW | RTLD_GLOBAL))
        return fail("cannot load appFw stub");
    (void)dl_iterate_phdr(appfw_cb, &g_ap_base);
    if (g_ap_base == 0u)
        return fail("appFw base not found");

    void *h_ui = dlopen("/pilot/pilot_menu_ui.so", RTLD_NOW | RTLD_GLOBAL);
    if (!h_ui)
        return fail("ui shim");
    PilotUiOption *(*shim_options)(size_t *) =
        (PilotUiOption * (*)(size_t *)) dlsym(h_ui, "ui_shim_options");
    if (!shim_options)
        return fail("ui shim symbol");

    void *h_ctrl = dlopen("/pilot/pilot_precapture_ctrl.so", RTLD_NOW | RTLD_LOCAL);
    if (!h_ctrl)
        return fail("ctrl .so");
    PilotStatus (*init_fn)(const PilotApi *) =
        (PilotStatus (*)(const PilotApi *))dlsym(h_ctrl, "pilot_module_init");
    if (!init_fn)
        return fail("init symbol");

    PilotFileApi fa = { sizeof(PilotFileApi), NULL, m_fread, m_fwrite, m_fappend,
                        NULL, NULL, NULL };
    PilotLogApi la = { m_log };
    PilotModuleLogApi mla = { NULL, m_mlog };
    PilotCpMemApi cpa = { sizeof(PilotCpMemApi), 0, m_cpread, m_cpwrite, m_cppatch, NULL, NULL };
    PilotApi api;
    memset(&api, 0, sizeof(api));
    api.abi_version = PILOT_ABI_VERSION;
    api.struct_size = sizeof(api);
    api.feature_flags = 0x3fu;
    api.time_utc = m_time;
    api.memory_read = m_mread;
    api.memory_patch = m_mpatch;
    api.file = &fa;
    api.log = &la;
    api.mlog = &mla;
    api.cp_mem = &cpa;
    api.version_string = "Pilot v0.2.1";

    if (init_fn(&api) != PILOT_STATUS_OK)
        return fail("init returned error");
    sleep(2);

    size_t n_opt = 0;
    PilotUiOption *opts = shim_options(&n_opt);
    if (!opts || n_opt < 6u) {
        printf("COLLECT_SMOKE_FAIL: options count=%u\n", (unsigned)n_opt);
        fflush(stdout);
        reboot(RB_POWER_OFF);
        for (;;)
            pause();
    }
    if (g_saw_lock)
        return fail("module entered safety lock (stub anchors not accepted)");

    /* Collect Mode ON.  The module runs its self-test in its own thread, so the
     * first attempts can legitimately be refused; retry until it sticks. */
    int turned_on = 0;
    for (int attempt = 0; attempt < 30; ++attempt) {
        opts[5].value = 1;
        opts[5].on_change(&opts[5], NULL);
        if (opts[5].value == 1) {
            turned_on = 1;
            break;
        }
        usleep(300 * 1000);
    }
    if (!turned_on)
        return fail("Collect Mode refused for 9 s (self-test never ready)");
    usleep(400 * 1000);

    /* Rising edge on the still-shooting status opens a window. */
    g_shoot_st = 1u;
    usleep(500 * 1000);

    /* What a pre-capture burst looks like: the count cluster moves, 0x011C goes
     * up, and the completion counter drops to 0 (the failing payload). */
    g_cp_plan = 7u;
    g_cp_18 = 3u;
    g_cp_1C = 5u;
    g_reg_set = 1u;
    g_reg_act = 1u;
    g_inh = 1u;
    usleep(300 * 1000);
    g_cp_inf = 0u;
    usleep(1500 * 1000);

    /* Collect Mode OFF. */
    opts[5].value = 0;
    opts[5].on_change(&opts[5], NULL);
    sleep(1);

    printf("TRACE_BEGIN\n%s\nTRACE_END\n", g_trace);

    const char *need[] = {
        "[WIN_BEGIN]",
        "kind=NORMAL",
        "cp_plan 0->7",
        "cp_18 0->3",
        "cp_1C 0->5",
        "reg_set =0",
        "reg_set 0->1",
        "cp_inf 2->0",
        "rx=",              /* v5.3.6: rx counter present in every [T=] line */
        "ap=(ok=",          /* v5.3.6: AP settle view present even when invalid */
        "[COLLECT_DONE]",
    };
    const char *missing = NULL;
    for (size_t i = 0; i < sizeof(need) / sizeof(need[0]); ++i) {
        if (!strstr(g_trace, need[i])) {
            missing = need[i];
            break;
        }
    }
    if (missing)
        return fail(missing);
    if (g_cp_writes != 0u || g_cp_patches != 0u) {
        printf("COLLECT_SMOKE_FAIL: unarmed run wrote CP (w=%u p=%u)\n",
               g_cp_writes, g_cp_patches);
        fflush(stdout);
        reboot(RB_POWER_OFF);
        for (;;)
            pause();
    }
    printf("SUMMARY init=%d ui_reg=%d lock=%d cp_writes=%u cp_patches=%u trace_bytes=%u\n",
           g_saw_init, g_saw_ui, g_saw_lock, g_cp_writes, g_cp_patches,
           (unsigned)g_trace_len);
    printf("COLLECT_SMOKE_PASS\n");
    fflush(stdout);
    reboot(RB_POWER_OFF);
    for (;;)
        pause();
}

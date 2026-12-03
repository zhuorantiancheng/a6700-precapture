/* The card stores ordinary-mode Pre-Capture intent and the additional bit
 * for each body slot. Sony still manages the camera's exposure settings. */
/* PRM_shoot_mode_dial_position (0x14A4), used by get_exposure_status. */
#define APPFW_MEMORY_DIAL_GETTER 0x02F91220u
#define APPFW_MEMORY_DIAL_OFF 0x08D8D1B8u
#define APPFW_MEMORY_MODEL_OFF 0x08D2E298u
#define APPFW_MEMORY_MENU_OFF 0x08D2303Cu
#define APPFW_MEMORY_LAYOUT_OFF 0x08D22FB4u
/* Input model 0x1003 (LOCK/S1), read by Sony via getter 0x02F884E0. */
#define APPFW_MEMORY_S1_OFF 0x08D7E0A0u

static uint32_t g_memory_dirty;
static uint32_t g_memory_value;
static int g_memory_callback_registered;
static uintptr_t g_memory_dial_off;
static int g_memory_last_dial = -1;
static int g_memory_normal_armed;
static int g_memory_normal_dirty;
static int g_memory_reapply;
static int g_memory_startup_icon_dial = -1;
static int g_disable_ready;
static int g_disable_running;

static void remember_mode(uint32_t slot)
{
    if (slot < 1u || slot > 3u)
        return;
    const uint32_t bit = 1u << (slot - 1u);
    int armed = -1;
    pthread_mutex_lock(&g_state_lock);
    if (!g_disable_requested) {
        armed = g_precap_armed;
        g_memory_dirty |= bit;
        if (armed)
            g_memory_value |= bit;
        else
            g_memory_value &= ~bit;
    }
    pthread_mutex_unlock(&g_state_lock);
    if (armed >= 0) {
        char msg[64];
        snprintf(msg, sizeof(msg), "slot=%u requested=%d", (unsigned)slot, armed);
        log_event("INFO", "MEMORY_REGISTER", msg);
    }
}

static int memory_config_matches(const PilotApi *api, const struct stage4_config *cfg)
{
    char buf[320] = { 0 };
    int32_t slots, armed, normal;
    return api->file->read &&
        api->file->read(api->file, CONFIG_FILE_NAME, buf, sizeof(buf) - 1u) == PILOT_STATUS_OK &&
        parse_json_int_key(buf, "\"memory_saved\"", &slots) && slots == (int32_t)cfg->memory_saved &&
        parse_json_int_key(buf, "\"memory_armed\"", &armed) && armed == (int32_t)cfg->memory_armed &&
        parse_json_int_key(buf, "\"normal_armed\"", &normal) && normal == cfg->normal_armed &&
        cfg_saved_normal_armed(buf) == cfg->normal_armed;
}

static int save_memory_changes(void)
{
    pthread_mutex_lock(&g_state_lock);
    const uint32_t dirty = g_memory_dirty;
    const int normal_dirty = g_memory_normal_dirty;
    if (!dirty && !normal_dirty) {
        pthread_mutex_unlock(&g_state_lock);
        return 1;
    }
    struct stage4_config next = g_cfg;
    next.memory_saved |= dirty;
    next.memory_armed = (next.memory_armed & ~dirty) | (g_memory_value & dirty);
    if (normal_dirty)
        next.normal_armed = g_memory_normal_armed;
    const int written = cfg_save_locked(g_api, &next);
    const int saved = written && memory_config_matches(g_api, &next);
    if (saved) {
        g_cfg = next;
        g_memory_dirty = 0;
        g_memory_normal_dirty = 0;
    }
    pthread_mutex_unlock(&g_state_lock);
    char msg[128];
    snprintf(msg, sizeof(msg), "changed=0x%x saved=0x%x on=0x%x normal=%d %s", (unsigned)dirty,
             (unsigned)next.memory_saved, (unsigned)next.memory_armed, next.normal_armed,
             saved ? "card readback OK" : written ? "card readback failed" : "card write failed");
    log_event(saved ? "INFO" : "WARN", "MEMORY_SAVE", msg);
    if (!saved) {
        ui_toast(dirty ? "MR PreCap save failed" : "State save failed", 1800u);
    } else if (dirty) {
        if (dirty == 1u || dirty == 2u || dirty == 4u) {
            const unsigned slot = dirty == 1u ? 1u : dirty == 2u ? 2u : 3u;
            snprintf(msg, sizeof(msg), "MR %u: PreCap %s", slot,
                     next.memory_armed & dirty ? "ON" : "OFF");
        } else {
            snprintf(msg, sizeof(msg), "MR PreCap saved");
        }
        ui_toast(msg, 1800u);
    }
    return saved;
}

/* Explicit changes in a normal shooting mode update its independent state. */
static int remember_manual_precap(int dial, int armed)
{
    int dirty = 0;
    pthread_mutex_lock(&g_state_lock);
    if (dial >= 0 && native_photo_dial(g_api, g_appfw_base) == dial) {
        /* A deliberate user change takes precedence over a pending recall. */
        g_memory_last_dial = dial;
        g_memory_reapply = 0;
        if (memory_slot_for_dial(dial) == 0) {
            g_memory_normal_armed = armed;
            dirty = g_memory_normal_dirty = armed != g_cfg.normal_armed;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
    return dirty;
}

/* The native shutter setting may change before the dial publishes its new
 * value. A native shutter event stops capture without changing stored intent. */
static void memory_observe_shutter_change(void)
{
    pthread_mutex_lock(&g_state_lock);
    if (native_photo_dial(g_api, g_appfw_base) != g_memory_last_dial)
        g_memory_reapply = 1;
    pthread_mutex_unlock(&g_state_lock);
}

static int cp_capture_restarted(const PilotApi *api)
{
    uint32_t mask;
    uint8_t cave[CP_STATE_TOTAL_BYTES];
    uint8_t code[CP_HOOKS_CODE_SIZE];
    return api->cp_mem->read(CP_HOOKS_STATE_BASE, cave, sizeof(cave)) == PILOT_STATUS_OK &&
        classify_cp_state(cave) == CP_STATE_EMPTY &&
        inspect_hook_sites(api, &mask) == 0 && !mask &&
        api->cp_mem->read(CP_HOOKS_CODE_BASE, code, sizeof(code)) == PILOT_STATUS_OK &&
        memcmp(code, CP_HOOKS_STOCK_CAVE, sizeof(code)) == 0;
}

/* A new verified CP instance needs a complete arm transaction, including a
 * fresh RAW baseline. Within the same instance retry a lost enable bit once. */
static int check_memory_gate(const PilotApi *api, uintptr_t base, int dial,
                             const struct stage4_config *cfg)
{
    uint8_t gate[4], expected[4];
    if (!memory_recall_ap_is_idle(api, base, dial) ||
        !api->cp_mem || !api->cp_mem->read ||
        api->cp_mem->read(CP_VA_G_F0, gate, sizeof(gate)) != PILOT_STATUS_OK)
        return 0;

    pthread_mutex_lock(&g_state_lock);
    memcpy(expected, g_last_gf, sizeof(expected));
    const int lost = memcmp(gate, expected, sizeof(gate)) != 0;
    const int changed = lost != g_precap_gate_lost;
    g_precap_gate_lost = lost;
    g_menu_options[0].value = !lost;
    pthread_mutex_unlock(&g_state_lock);

    if (changed) {
        char msg[96];
        snprintf(msg, sizeof(msg), "dial=%d slot=%d G=%02x%02x%02x%02x expected=%02x%02x%02x%02x",
                 dial, memory_slot_for_dial(dial), gate[0], gate[1], gate[2], gate[3],
                 expected[0], expected[1], expected[2], expected[3]);
        log_event(lost ? "WARN" : "INFO", lost ? "PRECAP_GATE_LOST" : "PRECAP_GATE_PRESENT", msg);
        notify_precap_fn_state();
    }
    if (!lost ||
        (gate[0] ^ expected[0]) != 0x10u || !(expected[0] & 0x10u) ||
        memcmp(gate + 1, expected + 1, sizeof(gate) - 1u) != 0)
        return !lost;

    if (!g_precap_cp_restart_pending && cp_capture_restarted(api)) {
        g_precap_cp_restart_pending = 1;
        log_event("INFO", "PRECAP_CP_RESTART", "stock hook sites and empty capture state verified");
    }
    if (g_precap_gate_recovered && !g_precap_cp_restart_pending)
        return 0;

    char toast[160];
    if (!apply_cp_precap_state_for_dial(1, 0, cfg, toast, sizeof(toast), dial, gate))
        return 0;
    g_precap_gate_recovered = 1;
    log_event("INFO", "PRECAP_GATE_RECOVERED", "restored CP enable bit while capture was idle");
    return 1;
}

static int apply_memory_mode(int dial)
{
    const int slot = memory_slot_for_dial(dial);
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    if (g_disable_requested || g_safe_stop || g_safety_locked || !g_safety_ready ||
        !g_uipc_v4_ok) {
        pthread_mutex_unlock(&g_state_lock);
        pthread_mutex_unlock(&g_cp_lock);
        return 1;
    }
    const uint32_t bit = slot > 0 && slot <= 3 ? 1u << (slot - 1) : 0u;
    const int dirty = (g_memory_dirty & bit) != 0;
    const int mapped = dirty || (g_cfg.memory_saved & bit) != 0;
    const int requested = slot == 0 ? g_memory_normal_armed
        : mapped && ((dirty ? g_memory_value : g_cfg.memory_armed) & bit) != 0;
    const int armed = g_precap_armed;
    const int recalling = dial != g_memory_last_dial || g_memory_reapply;
    const struct stage4_config cfg = g_cfg;
    const PilotApi *api = g_api;
    const uintptr_t base = g_appfw_base;
    pthread_mutex_unlock(&g_state_lock);
    if (dial < 0 || native_photo_dial(api, base) != dial) {
        pthread_mutex_unlock(&g_cp_lock);
        return 0;
    }
    if (!recalling) {
        const int mechanical = armed && shutter_read_enum(api, base, g_shutter_set_off) == SHUTTER_MECHANICAL;
        const int ok = !armed || mechanical || check_memory_gate(api, base, dial, &cfg);
        pthread_mutex_unlock(&g_cp_lock);
        return ok;
    }
    int applied = 1;
    if (requested || armed) {
        char toast[160];
        int change = requested != armed;
        if (requested && armed && shutter_read_enum(api, base, g_shutter_set_off) == SHUTTER_MECHANICAL) {
            /* A mode recall can load mechanical before the arm worker runs. */
            applied = apply_cp_precap_state(0, 0, NULL, toast, sizeof(toast));
            change = applied;
        }
        if (change) {
            /* An unregistered body mode owns its shutter setting. */
            applied = apply_cp_precap_state_for_dial(requested, slot == 0 || mapped,
                                                     &cfg, toast, sizeof(toast), dial, NULL);
            if (applied)
                ui_toast(toast, 3500u);
        } else if (applied && armed) {
            /* Commit the new dial even when its gate will need an idle retry. */
            (void)check_memory_gate(api, base, dial, &cfg);
        }
    }
    pthread_mutex_lock(&g_state_lock);
    if (applied) {
        g_memory_last_dial = dial;
        g_memory_reapply = 0;
        __atomic_store_n(&g_memory_startup_icon_dial, -1, __ATOMIC_RELEASE);
    } else {
        g_memory_reapply = 1;
    }
    g_menu_options[0].value = g_precap_armed && !g_precap_gate_lost;
    const int active = g_menu_options[0].value;
    pthread_mutex_unlock(&g_state_lock);
    pthread_mutex_unlock(&g_cp_lock);
    if (applied) {
        char msg[96];
        snprintf(msg, sizeof(msg), "dial=%d slot=%d saved=%d requested=%d active=%d",
                 dial, slot, slot == 0 || mapped, requested, active);
        log_event("INFO", "MEMORY_RECALL", msg);
    }
    return applied;
}

static PilotStatus set_memory_save_callback(PilotUiMemorySavedFn callback)
{
#ifdef STAGE4_HOST_TEST
    (void)callback;
    return PILOT_STATUS_OK;
#else
    PilotUiSetMemorySavedFn set_callback = (PilotUiSetMemorySavedFn)dlsym(
        RTLD_DEFAULT, PILOT_UI_SET_MEMORY_SAVED_SYMBOL);
    return set_callback ? set_callback(callback) : PILOT_STATUS_UNSUPPORTED;
#endif
}

static void register_memory_save_callback(void)
{
    g_memory_callback_registered = set_memory_save_callback(remember_mode) == PILOT_STATUS_OK;
    if (!g_memory_callback_registered)
        log_event("WARN", "MEMORY_UNAVAILABLE", "native memory registration unavailable");
}

static void resolve_memory_dial(const PilotApi *api, uintptr_t base)
{
    uint8_t code[20];
    g_memory_dial_off = 0;
    if (base && api && api->memory_read &&
        api->memory_read(base + APPFW_MEMORY_DIAL_GETTER, code, sizeof(code)) == PILOT_STATUS_OK &&
        decode_prop_getter(code, sizeof(code), APPFW_MEMORY_DIAL_GETTER) == APPFW_MEMORY_DIAL_OFF) {
        g_memory_dial_off = APPFW_MEMORY_DIAL_OFF;
        log_event("INFO", "MEMORY_DIAL_MAP", "verified 0x14a4 at 0x08d8d1b8, MR1/2/3=5/6/7");
    } else {
        log_event("WARN", "MEMORY_DIAL_UNAVAILABLE", "could not verify the native 0x14a4 dial getter");
    }
}

static int native_photo_dial(const PilotApi *api, uintptr_t base)
{
    uint32_t system, dial;
    if (!base || !g_memory_dial_off || !api || !api->memory_read ||
        api->memory_read(base + APPFW_MEMORY_MODEL_OFF, &system, sizeof(system)) != PILOT_STATUS_OK ||
        system != 2u ||
        api->memory_read(base + g_memory_dial_off, &dial, sizeof(dial)) != PILOT_STATUS_OK ||
        dial > 8u)
        return -1;
    return (int)dial;
}

static int memory_slot_for_dial(int dial)
{
    switch (dial) {
    case -1: return -1;
    case 5: return 1;
    case 6: return 2;
    case 7: return 3;
    default: return 0;
    }
}

static int memory_recall_ap_is_idle(const PilotApi *api, uintptr_t base, int dial)
{
    if (dial < 0 || native_photo_dial(api, base) != dial)
        return 0;

    const uintptr_t fields[] = {
        APPFW_MEMORY_MENU_OFF, APPFW_MEMORY_LAYOUT_OFF, g_reg_set_off, g_reg_act_off,
        g_play_gate_off[GATE_STILL_IMG_SHOOT], g_play_gate_off[GATE_STILL_SHOOT],
        g_play_gate_off[GATE_AF_ON], APPFW_MEMORY_S1_OFF,
    };
    const uintptr_t write_counts[] = {g_wbuf_s1_off, g_wbuf_s2_off};
    uint8_t value[4];
    for (size_t i = 0; i < sizeof(write_counts) / sizeof(write_counts[0]); ++i) {
        if (api->memory_read(base + write_counts[i], value, sizeof(value)) != PILOT_STATUS_OK ||
            (int32_t)rd_u32_le(value, 0u) > 0)
            return 0;
    }
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (api->memory_read(base + fields[i], value, sizeof(value)) != PILOT_STATUS_OK ||
            rd_u32_le(value, 0u) != 0u)
            return 0;
    }
    return native_photo_dial(api, base) == dial;
}

/* The first recall prepares CP with its gate off. The view then paints the
 * standby icon before recall can enable capture on a later idle poll. */
static int memory_startup_icon_ready(int dial)
{
    if (g_memory_last_dial >= 0)
        return 1;
#ifdef STAGE4_HOST_TEST
    extern int stage4_test_boot_icon_drawn(void);
    if (stage4_test_boot_icon_drawn())
        return 1;
#else
    int (*icon_ready)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, PILOT_UI_PRECAPTURE_ICON_READY_SYMBOL);
    if (!icon_ready)
        return 1;
    if (icon_ready()) {
        log_event("INFO", "PRECAP_BOOT_ICON_READY", "live-view widget acknowledged readiness");
        return 1;
    }
#endif
    if (__atomic_exchange_n(&g_memory_startup_icon_dial, dial, __ATOMIC_ACQ_REL) != dial)
        log_event("INFO", "PRECAP_BOOT_ICON_WAIT", "CP capture gate remains off");
    return 0;
}

/* The CP 0x1007 completion payload can stay nonzero after capture has drained.
 * Check the active sessions, queue and buffers, then resample AP for a late press. */
static int memory_recall_is_idle(const PilotApi *api, uintptr_t base, int dial)
{
    uint8_t ctrl[48], pool[56], ts[12], session[24];
    if (!memory_recall_ap_is_idle(api, base, dial) || !api->cp_mem || !api->cp_mem->read ||
        api->cp_mem->read(CP_VA_CTRL, ctrl, sizeof(ctrl)) != PILOT_STATUS_OK ||
        rd_u32_le(ctrl, 0x1Cu) || rd_u32_le(ctrl, 0x0Cu) ||
        api->cp_mem->read(CP_VA_RAW_POOL_FULL, pool, sizeof(pool)) != PILOT_STATUS_OK ||
        rd_u32_le(pool, 0x2Cu) ||
        api->cp_mem->read(CP_VA_TS_STATE, ts, sizeof(ts)) != PILOT_STATUS_OK || ts[4] ||
        api->cp_mem->read(CP_VA_SESS_STACK, session, sizeof(session)) != PILOT_STATUS_OK ||
        rd_u32_le(session, 0u) || rd_u32_le(session, 8u) || rd_u32_le(session, 16u))
        return 0;
    if (g_hooks_installed) {
        uint8_t state[CP_STATE_TOTAL_BYTES];
        if (api->cp_mem->read(CP_HOOKS_STATE_BASE, state, sizeof(state)) != PILOT_STATUS_OK)
            return 0;
        const enum cp_state_kind kind = classify_cp_state(state);
        if (kind != CP_STATE_EMPTY && (kind != CP_STATE_STAGE4 || count_active_tokens(state)))
            return 0;
    }
    return memory_recall_ap_is_idle(api, base, dial);
}

/* Follow AP focus and capture activity. Read the queue only while waiting for
 * the first buffered frame; never sample it while saving a burst. */
static int precapture_view_status(const PilotApi *api, uintptr_t base, int live, int previous)
{
    pthread_mutex_lock(&g_state_lock);
    const int armed = g_precap_armed && !g_precap_gate_lost &&
        !g_disable_requested && !g_safe_stop && !g_safety_locked;
    pthread_mutex_unlock(&g_state_lock);
    if (!live || !armed)
        return PILOT_PRECAPTURE_HIDDEN;

    uint8_t focus[4], shoot[4], shoot_act[4];
    if (api->memory_read(base + g_play_gate_off[GATE_AF_ON], focus, sizeof(focus)) != PILOT_STATUS_OK ||
        api->memory_read(base + g_play_gate_off[GATE_STILL_IMG_SHOOT], shoot, sizeof(shoot)) != PILOT_STATUS_OK ||
        api->memory_read(base + g_play_gate_off[GATE_STILL_SHOOT], shoot_act, sizeof(shoot_act)) != PILOT_STATUS_OK)
        return PILOT_PRECAPTURE_STANDBY;
    if (rd_u32_le(shoot, 0) || rd_u32_le(shoot_act, 0))
        return previous >= PILOT_PRECAPTURE_BUFFERING ? PILOT_PRECAPTURE_RECORDING : PILOT_PRECAPTURE_STANDBY;
    if (!rd_u32_le(focus, 0))
        return PILOT_PRECAPTURE_STANDBY;
    if (previous == PILOT_PRECAPTURE_BUFFERING)
        return previous;

    int buffering = 0;
    if (pthread_mutex_trylock(&g_cp_lock) == 0) {
        uint8_t queue[4];
        buffering = api->cp_mem && api->cp_mem->read &&
            api->cp_mem->read(CP_VA_CTRL + 0x0Cu, queue, sizeof(queue)) == PILOT_STATUS_OK &&
            rd_u32_le(queue, 0) != 0u;
        pthread_mutex_unlock(&g_cp_lock);
    }
    return buffering ? PILOT_PRECAPTURE_BUFFERING : PILOT_PRECAPTURE_STANDBY;
}

#ifndef STAGE4_HOST_TEST
static void monitor_memory_modes(const PilotApi *api)
{
    int previous = -1;
    unsigned stable = 0;
    unsigned save_retry_ticks = 0;
    unsigned recall_check_ticks = 0;
    int displayed = PILOT_PRECAPTURE_HIDDEN;
    const PilotUiSetPrecaptureStatusFn show = (PilotUiSetPrecaptureStatusFn)dlsym(
        RTLD_DEFAULT, PILOT_UI_SET_PRECAPTURE_STATUS_SYMBOL);
    for (;;) {
        pthread_mutex_lock(&g_state_lock);
        const int stopping = g_disable_requested;
        const uintptr_t base = g_appfw_base;
        pthread_mutex_unlock(&g_state_lock);
        if (stopping || !base) {
            if (show && displayed != PILOT_PRECAPTURE_HIDDEN)
                (void)show(PILOT_PRECAPTURE_HIDDEN);
            return;
        }
        if (save_retry_ticks)
            --save_retry_ticks;
        else if (!save_memory_changes())
            save_retry_ticks = 13u;
        uint32_t menu, layout;
        const int live = api->memory_read(base + APPFW_MEMORY_MENU_OFF, &menu, sizeof(menu)) == PILOT_STATUS_OK &&
            menu == 0u &&
            api->memory_read(base + APPFW_MEMORY_LAYOUT_OFF, &layout, sizeof(layout)) == PILOT_STATUS_OK && layout == 0u;
        const int observed = native_photo_dial(api, base);
        pthread_mutex_lock(&g_state_lock);
        if (observed >= 0 && g_memory_last_dial >= 0 && observed != g_memory_last_dial)
            g_memory_reapply = 1;
        pthread_mutex_unlock(&g_state_lock);
        const int dial = live ? observed : -1;
        if (dial != previous || dial < 0) {
            __atomic_store_n(&g_memory_startup_icon_dial, -1, __ATOMIC_RELEASE);
            stable = 0;
            recall_check_ticks = 0;
        } else if (stable < 3u) {
            ++stable;
        }
        if (recall_check_ticks) {
            --recall_check_ticks;
        } else if (stable == 3u) {
            (void)apply_memory_mode(dial);
            recall_check_ticks = 6u;
        }
        if (show) {
            const int preparing = dial >= 0 &&
                __atomic_load_n(&g_memory_startup_icon_dial, __ATOMIC_ACQUIRE) == dial;
            const int status = preparing ? PILOT_PRECAPTURE_STANDBY
                : precapture_view_status(api, base, dial >= 0, displayed);
            if (status != displayed && show(status) == PILOT_STATUS_OK)
                displayed = status;
        }
        previous = dial;
        sleep_ms(150u);
    }
}
#endif

static void *prepare_disable_worker(void *unused)
{
    (void)unused;
    char toast[160];
    pthread_mutex_lock(&g_cp_lock);
    pthread_mutex_lock(&g_state_lock);
    const int armed = g_precap_armed;
    g_collect_on = 0;
    g_collect_stop_req = 1;
    g_menu_options[4].value = 0;
    pthread_mutex_unlock(&g_state_lock);

    if (armed)
        (void)apply_cp_precap_state(0, 1, NULL, toast, sizeof(toast));
    if (!g_precap_armed && g_hooks_installed)
        (void)unhook_cp_ram_to_stock(toast, sizeof(toast));
    /* An arm attempt can have installed the backup guards before any capture
     * hook was installed. Reset those call sites on module disable as well. */
    const int backup_restored = !g_precap_armed && !g_hooks_installed &&
        (!g_uipc_v4_ok || g_safe_stop || (!g_safety_locked && configure_backup_guard(g_api, 0)));
    if (!g_precap_armed && g_shutter_restore_pending)
        (void)shutter_restore_when_idle(g_api, g_appfw_base);
    pthread_mutex_lock(&g_state_lock);
    const int drained = backup_restored && !g_precap_armed && !g_hooks_installed && !g_collect_running &&
        !g_shutter_restore_pending;
    const int has_save_callback = g_memory_callback_registered;
    g_menu_options[0].value = g_precap_armed;
    pthread_mutex_unlock(&g_state_lock);
    pthread_mutex_unlock(&g_cp_lock);

    const int state_saved = save_memory_changes();
    if (drained && state_saved)
        (void)set_native_shortcut_callbacks(0);
    const int ready = drained && state_saved && assign_photo_key(0) == PILOT_STATUS_OK &&
        (!has_save_callback || set_memory_save_callback(NULL) == PILOT_STATUS_OK);
    pthread_mutex_lock(&g_state_lock);
    g_disable_ready = ready;
    g_disable_running = 0;
    if (ready) {
        g_memory_callback_registered = 0;
    }
    pthread_mutex_unlock(&g_state_lock);
    log_event(ready ? "INFO" : "WARN", "DISABLE_PREPARE", ready ? "stock input and capture restored" : "retry when idle");
    ui_toast(ready ? "Ready to disable" : "Wait, then retry", 1800u);
    return NULL;
}

__attribute__((visibility("default")))
PilotStatus pilot_precapture_prepare_disable_v1(void)
{
    if (pthread_mutex_trylock(&g_cp_lock) != 0)
        return PILOT_STATUS_CONFLICT;
    pthread_mutex_lock(&g_state_lock);
    if (g_disable_ready || g_disable_running) {
        const int ready = g_disable_ready;
        pthread_mutex_unlock(&g_state_lock);
        pthread_mutex_unlock(&g_cp_lock);
        return ready ? PILOT_STATUS_OK : PILOT_STATUS_CONFLICT;
    }
    g_disable_requested = 1;
    g_disable_running = 1;
    pthread_mutex_unlock(&g_state_lock);
    pthread_mutex_unlock(&g_cp_lock);
#ifdef STAGE4_HOST_TEST
    (void)prepare_disable_worker(NULL);
    return g_disable_ready ? PILOT_STATUS_OK : PILOT_STATUS_CONFLICT;
#else
    pthread_t thread;
    if (pthread_create(&thread, NULL, prepare_disable_worker, NULL) == 0) {
        (void)pthread_detach(thread);
        return PILOT_STATUS_CONFLICT;
    }
    pthread_mutex_lock(&g_state_lock);
    g_disable_running = 0;
    pthread_mutex_unlock(&g_state_lock);
    return PILOT_STATUS_SYSTEM;
#endif
}

#ifdef STAGE4_HOST_TEST
static void reset_memory_modes_for_test(void)
{
    g_memory_dirty = 0;
    g_memory_dial_off = 0;
    g_memory_value = 0;
    g_memory_callback_registered = 0;
    g_memory_last_dial = -1;
    g_memory_normal_armed = 0;
    g_memory_normal_dirty = 0;
    g_memory_reapply = 0;
    __atomic_store_n(&g_memory_startup_icon_dial, -1, __ATOMIC_RELEASE);
    g_disable_ready = 0;
    g_disable_running = 0;
}
void stage4_test_save_memory_mode(uint32_t slot)
{
    remember_mode(slot);
    save_memory_changes();
}
void stage4_test_apply_memory_mode(int slot)
{
    const int dial = native_photo_dial(g_api, g_appfw_base);
    if (memory_slot_for_dial(dial) == slot)
        (void)apply_memory_mode(dial);
}
void stage4_test_flush_memory_changes(void) { save_memory_changes(); }
int stage4_test_precapture_view_status(int live, int previous)
{
    return precapture_view_status(g_api, g_appfw_base, live, previous);
}
#endif

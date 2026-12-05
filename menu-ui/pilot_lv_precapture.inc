/* The Sony ILCE-6700 2.00 still-view layouts already contain Timeshifticon.
 * Its picture selector writes the resource ID at parameter offset 0x3c. */
#define APPFW_LV_PRECAPTURE_PICTURE_TYPE 0x8344370u
#define APPFW_LV_LCD_PRECAPTURE_INDEX    48u /* No1431_Timeshifticon */
#define APPFW_LV_EVF_PRECAPTURE_INDEX    36u /* No760_Timeshifticon */
#define APPFW_LV_PICTURE_PARAM_GET_OFF   0x1971AB0u
#define APPFW_LV_PICTURE_UPDATE_OFF      0x1972B1Cu
#define APPFW_LV_PICTURE_PARAM_OFF       0x1D0u
#define APPFW_LV_PICTURE_VISIBLE_OFF     0x2Cu
#define APPFW_LV_PRECAPTURE_PICTURE_RID  0x3cu
#define APPFW_PRECAPTURE_STATUS_PROP    0x1b3eu
#define APPFW_VIEW_INIT_LAYOUT_SLOT     0x49FACA8u
#define APPFW_VIEW_INIT_LAYOUT_ORIG     0x19453D4u
#define APPFW_VIEW_LAYOUT_ROW_SIZE      0x60u
#define APPFW_VIEW_LAYOUT_CP_FLAG       0x58u

typedef void (*lv_init_layout_fn)(void *view, uint32_t screen,
                                  const uint8_t *layout, size_t count);

static int g_lv_precapture_status;
static int g_lv_precapture_rendered_status[2];
static int g_lv_precapture_presenter;
static const char *g_lv_precapture_reason[2];
static unsigned g_lv_precapture_displays;
static void *g_lv_precapture_drawn[2];
static lv_init_layout_fn g_orig_init_layout;
static const uint32_t lv_precapture_rids[] = {
    [PILOT_PRECAPTURE_STANDBY] = 0x02004A81u,   /* White */
    [PILOT_PRECAPTURE_BUFFERING] = 0x02004A8Au, /* Green camera and first frame */
    [PILOT_PRECAPTURE_RECORDING] = 0x02004A8Eu, /* Entire icon grey */
};

static int lv_precapture_layout_matches(const uint8_t *record, uint32_t index)
{
    return *(const uintptr_t *)record == g_appfw_base + APPFW_LV_PRECAPTURE_PICTURE_TYPE &&
           *(const uint32_t *)(record + 8u) == index;
}

static void lv_precapture_init_layout(void *view, uint32_t screen,
                                     const uint8_t *layout, size_t count)
{
    uint8_t *memory_layout = memory_hint_layout(screen, layout, count);
    if (memory_layout) {
        g_orig_init_layout(view, screen, memory_layout, count + 1u);
        free(memory_layout);
        return;
    }
    const uintptr_t address = (uintptr_t)layout;
    const int lcd = (g_lv_precapture_displays & 1u) && address == g_appfw_base + APPFW_LV_LCD_LAYOUT_OFF;
    const int evf = (g_lv_precapture_displays & 2u) && address == g_appfw_base + APPFW_LV_EVF_LAYOUT_OFF;
    const uint32_t idx = evf ? APPFW_LV_EVF_PRECAPTURE_INDEX : APPFW_LV_LCD_PRECAPTURE_INDEX;
    uint8_t *copy = NULL;
    if ((lcd || evf) && idx < count && count <= 999u) {
        __atomic_store_n(&g_lv_precapture_rendered_status[evf], PILOT_PRECAPTURE_HIDDEN, __ATOMIC_RELEASE);
        g_lv_precapture_drawn[evf] = NULL;
        const size_t row = idx * APPFW_VIEW_LAYOUT_ROW_SIZE;
        if (lv_precapture_layout_matches(layout + row, idx) &&
            layout[row + APPFW_VIEW_LAYOUT_CP_FLAG] == 1u) {
            const size_t bytes = count * APPFW_VIEW_LAYOUT_ROW_SIZE;
            copy = malloc(bytes);
            if (copy) {
                /* Create the camera's picture as an AP widget. The native
                 * constructor consumes these records and owns the widget. */
                memcpy(copy, layout, bytes);
                copy[row + APPFW_VIEW_LAYOUT_CP_FLAG] = 0u;
            }
        }
    }
    g_orig_init_layout(view, screen, copy ? copy : layout, count);
    if (lcd || evf) {
        char message[112];
        snprintf(message, sizeof(message), "PILOT_LV_PRECAP_LAYOUT display=%s idx=%u ap_copy=%d",
                 evf ? "EVF" : "LCD", idx, copy != NULL);
        ui_log(message);
    }
    free(copy);
}

static void lv_install_precapture_layout(unsigned displays)
{
    const uintptr_t addr = g_appfw_base + APPFW_VIEW_INIT_LAYOUT_SLOT;
    const uintptr_t expected = g_appfw_base + APPFW_VIEW_INIT_LAYOUT_ORIG;
    g_orig_init_layout = (lv_init_layout_fn)expected;
    g_lv_precapture_displays = displays;
    if (patch_got_ptr(addr, expected, (uintptr_t)lv_precapture_init_layout) != PILOT_STATUS_OK)
        ui_log("PILOT_LV_PRECAP_ERR layout_init");
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_precapture_status_v1(int status)
{
    if (status < PILOT_PRECAPTURE_HIDDEN || status > PILOT_PRECAPTURE_RECORDING)
        return PILOT_STATUS_INVALID_ARGUMENT;
    if (!g_lv_ui_available)
        return PILOT_STATUS_DISABLED;
    const int old = __atomic_exchange_n(&g_lv_precapture_status, status, __ATOMIC_ACQ_REL);
    const int display = __atomic_load_n(&g_lv_precapture_presenter, __ATOMIC_ACQUIRE);
    if (old != status) {
        for (int i = 0; i < 2; ++i)
            __atomic_store_n(&g_lv_precapture_rendered_status[i], PILOT_PRECAPTURE_HIDDEN, __ATOMIC_RELEASE);
    }
    if (old != status || (status != PILOT_PRECAPTURE_HIDDEN &&
        __atomic_load_n(&g_lv_precapture_rendered_status[display], __ATOMIC_ACQUIRE) != status))
        native_publish_display_update(APPFW_PRECAPTURE_STATUS_PROP);
    return PILOT_STATUS_OK;
}

__attribute__((visibility("default")))
int pilot_ui_precapture_icon_ready_v1(void)
{
    const int status = __atomic_load_n(&g_lv_precapture_status, __ATOMIC_ACQUIRE);
    const int display = __atomic_load_n(&g_lv_precapture_presenter, __ATOMIC_ACQUIRE);
    return status != PILOT_PRECAPTURE_HIDDEN &&
           __atomic_load_n(&g_lv_precapture_rendered_status[display], __ATOMIC_ACQUIRE) == status;
}

static void lv_precapture_icon_result(int is_evf, const char *reason, int status)
{
    if (g_lv_precapture_reason[is_evf] == reason &&
        __atomic_load_n(&g_lv_precapture_rendered_status[is_evf], __ATOMIC_ACQUIRE) == status)
        return;
    g_lv_precapture_reason[is_evf] = reason;
    char message[128];
    snprintf(message, sizeof(message), "PILOT_LV_PRECAP display=%s status=%d result=%s",
             is_evf ? "EVF" : "LCD", status, reason);
    ui_log(message);
    __atomic_store_n(&g_lv_precapture_rendered_status[is_evf], status, __ATOMIC_RELEASE);
}

static void lv_apply_precapture_icon(void *presenter, int is_evf)
{
    const int active = __atomic_load_n(&g_lv_precapture_status, __ATOMIC_ACQUIRE);
    const int status = photo_key_still_view() && !native_fn_visible()
        ? active : PILOT_PRECAPTURE_HIDDEN;
    if (!presenter)
        return;
    __atomic_store_n(&g_lv_precapture_presenter, is_evf, __ATOMIC_RELEASE);
    if (!status && !g_lv_precapture_drawn[is_evf]) {
        if (active)
            lv_precapture_icon_result(is_evf, "view_inactive", PILOT_PRECAPTURE_HIDDEN);
        return;
    }

    const uint32_t idx = is_evf ? APPFW_LV_EVF_PRECAPTURE_INDEX : APPFW_LV_LCD_PRECAPTURE_INDEX;
    const uintptr_t layout_off = is_evf ? APPFW_LV_EVF_LAYOUT_OFF : APPFW_LV_LCD_LAYOUT_OFF;
    const uintptr_t got_off = is_evf ? APPFW_LV_EVF_LAYOUT_GOT_OFF : APPFW_LV_LCD_LAYOUT_GOT_OFF;
    const uint8_t *layout = *(const uint8_t **)(g_appfw_base + got_off);
    const uint8_t *p = presenter;
    uint8_t *view = *(uint8_t **)(p + 8u);
    const uint8_t *model = *(const uint8_t **)(p + 16u);
    if (!view || model != view + 16u || (uintptr_t)layout != g_appfw_base + layout_off) {
        lv_precapture_icon_result(is_evf, "layout", PILOT_PRECAPTURE_HIDDEN);
        return;
    }

    const uintptr_t *view_vtable = *(const uintptr_t **)view;
    const uint64_t count = *(uint64_t *)(view + APPFW_VIEW_WIDGET_COUNT_OFF);
    if (!view_vtable || view_vtable[6] != g_appfw_base + APPFW_VIEW_MODEL_GET_OFF ||
        count <= idx || count > 999u) {
        lv_precapture_icon_result(is_evf, "view_model", PILOT_PRECAPTURE_HIDDEN);
        return;
    }
    const uint8_t *record = layout + idx * APPFW_VIEW_LAYOUT_ROW_SIZE;
    const uintptr_t *entry = (const uintptr_t *)(model + idx * 0x18u);
    if (!lv_precapture_layout_matches(record, idx) ||
        entry[0] != *(const uintptr_t *)(g_appfw_base + APPFW_LV_PRECAPTURE_PICTURE_TYPE)) {
        lv_precapture_icon_result(is_evf, "picture_type", PILOT_PRECAPTURE_HIDDEN);
        return;
    }

    void *widget = *(void **)(view + APPFW_VIEW_WIDGETS_OFF + idx * 8u);
    if (!widget || entry[2] != (uintptr_t)widget + APPFW_LV_PICTURE_PARAM_OFF) {
        lv_precapture_icon_result(is_evf, "missing_widget", PILOT_PRECAPTURE_HIDDEN);
        return;
    }
    const uintptr_t *vtable = *(const uintptr_t **)widget;
    if (!vtable || vtable[0x140u / 8u] != g_appfw_base + APPFW_LV_PICTURE_PARAM_GET_OFF ||
        vtable[0x150u / 8u] != g_appfw_base + APPFW_LV_PICTURE_UPDATE_OFF) {
        lv_precapture_icon_result(is_evf, "widget_methods", PILOT_PRECAPTURE_HIDDEN);
        return;
    }
    lv_text_widget_update_fn update = (lv_text_widget_update_fn)vtable[0x150u / 8u];

    if (!status) {
        if (g_lv_precapture_drawn[is_evf] == widget)
            update(widget);
        g_lv_precapture_drawn[is_evf] = NULL;
        lv_precapture_icon_result(is_evf, "hidden", PILOT_PRECAPTURE_HIDDEN);
        return;
    }

    /* Render the same three native image resources on both displays.
     * Leave native view parameters intact after rendering. */
    uint32_t *rid = (uint32_t *)(entry[2] + APPFW_LV_PRECAPTURE_PICTURE_RID);
    uint8_t *visible = (uint8_t *)(entry[2] + APPFW_LV_PICTURE_VISIBLE_OFF);
    const uint32_t stock = *rid;
    const uint8_t stock_visible = *visible;
    *rid = lv_precapture_rids[status];
    *visible = 1u;
    update(widget);
    *visible = stock_visible;
    *rid = stock;
    g_lv_precapture_drawn[is_evf] = widget;
    if (__atomic_load_n(&g_lv_precapture_status, __ATOMIC_ACQUIRE) == status)
        lv_precapture_icon_result(is_evf, "drawn", status);
}

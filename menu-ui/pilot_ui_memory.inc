/* Both pages of the native Camera Set. Memory picker have a body-slot
 * confirmation branch that calls the native register command (0x2043). */
#define APPFW_MEMORY_SELECTED_SLOT 0x08D843B4u
#define APPFW_MEMORY_CURSOR_ITEM 0x2183778u
#define APPFW_MEMORY_CONFIRM 0x2A1D2A0u
#define APPFW_MEMORY_CONFIRM_PAGE2 0x2A1E68Cu
#define APPFW_GOT_MEMORY_CONFIRM 0x4E91EA0u
#define APPFW_GOT_MEMORY_CONFIRM_PAGE2 0x4F19A58u
#define PILOT_RID_MEMORY_PRECAPTURE 0x02FFFF52u
#define APPFW_MEMORY_VIEW_COUNT_OFF 0x5DD0u

static const struct {
    uint32_t screen, count, title, first_body_item;
    uintptr_t layout, update_slot, update, cursor;
} memory_picker_pages[] = {
    {0x2C2u, 64u, 7u, 0x24u, 0x4FCF5D0u, 0x4C748D0u, 0x2654B8Cu, 0x87C8u},
    {0x2C4u, 27u, 18u, 0x18u, 0x5010E50u, 0x4C743C0u, 0x264C8DCu, 0x1150u},
};

static PilotUiMemorySavedFn g_memory_saved_action;
static int g_memory_confirm_bound;
static unsigned g_memory_hint_pages;

/* The view owns its widget array. The layout is just the constructor input.
 * Keep the native title and footer controls and use the space left of them. */
static uint8_t *memory_hint_layout(uint32_t screen, const uint8_t *layout, size_t count)
{
    if (!g_memory_hint_pages || !__atomic_load_n(&g_memory_saved_action, __ATOMIC_ACQUIRE))
        return NULL;
    for (size_t i = 0; i < sizeof(memory_picker_pages) / sizeof(memory_picker_pages[0]); ++i) {
        if (!(g_memory_hint_pages & (1u << i)) || screen != memory_picker_pages[i].screen ||
            (uintptr_t)layout != g_appfw_base + memory_picker_pages[i].layout ||
            count != memory_picker_pages[i].count)
            continue;
        const size_t row_size = APPFW_LAYOUT_ITEM_SIZE;
        const uint8_t *title = layout + memory_picker_pages[i].title * row_size;
        if (*(const uintptr_t *)title != g_appfw_base + NATIVE_VIEW_STRING_TYPE)
            return NULL;
        uint8_t *copy = malloc((count + 1u) * row_size);
        if (copy) {
            memcpy(copy, layout, count * row_size);
            uint8_t *hint = copy + count * row_size;
            memcpy(hint, title, row_size);
            *(uint32_t *)(hint + 8u) = (uint32_t)count;
            *(const char **)(hint + 16u) = "PreCaptureEnabled";
            *(int32_t *)(hint + 0x20u) = 12;
            *(int32_t *)(hint + 0x24u) = 428;
            *(int32_t *)(hint + 0x28u) = 134;
            *(uint32_t *)(hint + 0x34u) = PILOT_RID_EMPTY;
        }
        return copy;
    }
    return NULL;
}

static void memory_picker_update(void *presenter, uint32_t flag, unsigned page)
{
    const uint8_t *object = presenter;
    const uint8_t *view = *(const uint8_t *const *)(object + 8u);
    const uintptr_t *params = *(const uintptr_t *const *)(object + 16u);
    const size_t count = memory_picker_pages[page].count;
    if (view && params == (const uintptr_t *)(view + 16u) &&
        *(const size_t *)(view + APPFW_MEMORY_VIEW_COUNT_OFF) == count + 1u) {
        const uintptr_t *hint = params + count * 3u;
        if (hint[0] == *(const uintptr_t *)(g_appfw_base + NATIVE_VIEW_STRING_TYPE) && hint[2]) {
            int (*is_armed)(void) = __atomic_load_n(&g_native_shortcut_is_armed, __ATOMIC_ACQUIRE);
            /* The highlight follows the presenter cursor. The slot in the
             * registration model is committed by the confirmation handler. */
            const uint32_t item = ((uint32_t (*)(const void *))(g_appfw_base + NATIVE_PRESENTER_CURSOR_ITEM))(
                object + memory_picker_pages[page].cursor);
            const int show = __atomic_load_n(&g_memory_saved_action, __ATOMIC_ACQUIRE) &&
                is_armed && photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u) &&
                item - memory_picker_pages[page].first_body_item < 3u && is_armed();
            *(uint32_t *)(hint[2] + 0x30u) = show ? PILOT_RID_MEMORY_PRECAPTURE : PILOT_RID_EMPTY;
        }
    }
    ((void (*)(void *, uint32_t))(g_appfw_base + memory_picker_pages[page].update))(presenter, flag);
}

static void memory_picker_update_summary(void *presenter, uint32_t flag)
{
    memory_picker_update(presenter, flag, 0u);
}

static void memory_picker_update_details(void *presenter, uint32_t flag)
{
    memory_picker_update(presenter, flag, 1u);
}

static uint32_t confirm_memory(void *ctrl, void *ev, uintptr_t offset, uint32_t first)
{
    const PilotUiMemorySavedFn action = __atomic_load_n(&g_memory_saved_action, __ATOMIC_ACQUIRE);
    uint32_t slot = 0;
    if (action && photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u)) {
        typedef uint32_t (*cursor_item_fn)(const void *);
        const uint32_t item = ((cursor_item_fn)(g_appfw_base + APPFW_MEMORY_CURSOR_ITEM))(
            (const uint8_t *)ctrl + APPFW_293_CURSOR_OBJ_OFF);
        if (item >= first && item < first + 3u)
            slot = first + 3u - item;
    }
    const uint32_t consumed = ((ctrl_event_fn)(g_appfw_base + offset))(ctrl, ev);
    /* Verify the slot the native handler actually selected. The native body
     * branch issues the registration request and returns consumed. */
    if (consumed && slot && photo_key_property_is(APPFW_MEMORY_SELECTED_SLOT, slot - 1u))
        action(slot);
    return consumed;
}

static uint32_t memory_confirm(void *ctrl, void *ev)
{
    return confirm_memory(ctrl, ev, APPFW_MEMORY_CONFIRM, 0x24u);
}

static uint32_t memory_confirm_page2(void *ctrl, void *ev)
{
    return confirm_memory(ctrl, ev, APPFW_MEMORY_CONFIRM_PAGE2, 0x18u);
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_memory_saved_v1(PilotUiMemorySavedFn action)
{
    if (action && (!g_installed || !g_memory_confirm_bound))
        return PILOT_STATUS_UNSUPPORTED;
    __atomic_store_n(&g_memory_saved_action, action, __ATOMIC_RELEASE);
    return PILOT_STATUS_OK;
}

static void bind_memory_saved_confirmation(void)
{
    const PilotStatus first = patch_got_ptr(g_appfw_base + APPFW_GOT_MEMORY_CONFIRM,
        g_appfw_base + APPFW_MEMORY_CONFIRM, (uintptr_t)memory_confirm);
    const PilotStatus second = patch_got_ptr(g_appfw_base + APPFW_GOT_MEMORY_CONFIRM_PAGE2,
        g_appfw_base + APPFW_MEMORY_CONFIRM_PAGE2, (uintptr_t)memory_confirm_page2);
    g_memory_confirm_bound = first == PILOT_STATUS_OK || second == PILOT_STATUS_OK;
    const uintptr_t hooks[] = {(uintptr_t)memory_picker_update_summary, (uintptr_t)memory_picker_update_details};
    const PilotStatus confirmations[] = {first, second};
    for (size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); ++i) {
        if (confirmations[i] == PILOT_STATUS_OK && patch_got_ptr(
                g_appfw_base + memory_picker_pages[i].update_slot,
                g_appfw_base + memory_picker_pages[i].update, hooks[i]) == PILOT_STATUS_OK)
            g_memory_hint_pages |= 1u << i;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "PILOT_UI_MEMORY_BIND page1=%d page2=%d hint_pages=%u",
             first, second, g_memory_hint_pages);
    ui_log(msg);
}

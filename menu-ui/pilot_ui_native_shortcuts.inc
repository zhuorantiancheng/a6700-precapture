/* ILCE-6700 2.00. Both copies of the chooser's RAM table go through the
 * native builders. Keep the native Unassigned option available and use its
 * descriptor in a separate group. The confirmation hook owns that group. */
#define NATIVE_SHORTCUT_CATEGORY_RID 0x02FFFF50u
#define NATIVE_UNASSIGNED_RID 0x0204E0ACu
#define NATIVE_UNASSIGNED_ITEM 0x4AFu
#define NATIVE_EMPTY_ITEM 0x820u
#define NATIVE_CHOOSER_TARGET 0x08D34984u
#define NATIVE_CHOOSER_ITEM 0x08D34990u
#define NATIVE_CHOOSER_TAB 0x08D343A4u
#define NATIVE_CHOOSER_GROUP 0x08D343C8u
#define NATIVE_CHOOSER_LAYER 0x08D83DE8u
#define NATIVE_CHOOSER_INIT 0x29F27D4u
#define NATIVE_CHOOSER_SET_CURSOR 0x29F19A8u
#define NATIVE_CHOOSER_REFRESH_ITEM 0x29F06F8u
#define NATIVE_CHOOSER_UPDATE 0x25CB008u
#define NATIVE_CHOOSER_UPDATE_SLOT 0x4C6D0B8u
#define NATIVE_CHOOSER_LIST_TYPE_GOT 0x4EFDF10u
#define NATIVE_CHOOSER_LIST_INDEX 4u
#define NATIVE_CHOOSER_RADIO_OFF 0x230u
#define NATIVE_CHOOSER_NO_RADIO 0xFFu
#define NATIVE_CHOOSER_FIRST_CURRENT_ROW 7u
#define NATIVE_CHOOSER_UPDATE_FLAG_OFF 0x299Cu
#define NATIVE_FN_CURSOR 0x08D344ACu
#define NATIVE_FN_STILL_PRESENTER_UPDATE 0x25DF178u
#define NATIVE_FN_STILL_PRESENTER_UPDATE_SLOT 0x4C6E300u
#define NATIVE_FN_ICON_LAYOUT 0x3822038u
#define NATIVE_FN_IMAGE_TYPE_PTR 0x4E72828u
#define NATIVE_FN_SETTINGS_UPDATE 0x26585F0u
#define NATIVE_FN_SETTINGS_UPDATE_SLOT 0x4C74BE8u
#define NATIVE_FN_SETTINGS_STILL_TILES 0x3825DA0u
#define NATIVE_PRESENTER_CURSOR_ITEM 0x21F9F20u
#define NATIVE_FN_SETTINGS_CURSOR_OFF 0x1278u
#define NATIVE_FN_SETTINGS_UPDATE_FLAG_OFF 0x2894u
#define NATIVE_FN_SETTINGS_STILL_TITLE 8u
#define NATIVE_FN_SETTINGS_ICON_TYPE 0x8344370u
#define NATIVE_VIEW_STRING_TYPE 0x8343B90u
#define NATIVE_PRECAP_TOGGLE_TITLE_RID 0x02FFFF51u
#define NATIVE_KEY_OVERVIEW_UPDATE_SLOT 0x4C73250u
#define NATIVE_KEY_OVERVIEW_UPDATE 0x26373B0u
#define NATIVE_KEY_OVERVIEW_DESCRIBE 0x22DD8A0u
#define NATIVE_KEY_OVERVIEW_TABLE 0x08C0B880u
#define NATIVE_KEY_OVERVIEW_GROUP_OFF 0x8CCu
#define NATIVE_KEY_OVERVIEW_CURSOR_OFF 0x8DCu
#define NATIVE_KEY_OVERVIEW_UPDATE_FLAG_OFF 0x27ACu
#define NATIVE_KEY_OVERVIEW_PARAM_INDEX 4u
#define NATIVE_KEY_OVERVIEW_PARAM_TYPE_GOT 0x4E4E8D8u
#define NATIVE_KEY_OVERVIEW_ROW_RIDS_OFF 0x84u
#define NATIVE_KEY_OVERVIEW_ROW_BADGE_OFF 0xE8u
#define NATIVE_KEY_OVERVIEW_ROW_BADGE_STRIDE 0x14u
#define NATIVE_KEY_OVERVIEW_ROWS 6u
#define NATIVE_FN_PRECAP_ON_RID 0x02004A81u
#define NATIVE_FN_PRECAP_OFF_RID 0x02004ABCu
#define NATIVE_FN_PRESENTATION_PROPERTY 0x1136u
#define NATIVE_MODEL_LOCK 0x3137990u
#define NATIVE_MODEL_UNLOCK 0x313759Cu
#define NATIVE_MODEL_MARK_CHANGED 0x2D0D52Cu
#define NATIVE_MODEL_POST_UPDATE 0x2CEEE6Cu

struct native_shortcut_item {
    uint32_t id, page;
};

struct native_shortcut_group {
    uint32_t name, source_group, count;
    struct native_shortcut_item items[23];
};

struct native_shortcut_tab {
    uint32_t count;
    struct native_shortcut_group groups[14];
};

struct native_shortcut_table {
    uint32_t pages, tab_count;
    struct native_shortcut_tab tabs[5];
};

_Static_assert(sizeof(struct native_shortcut_group) == 0xc4u, "chooser group layout");
_Static_assert(sizeof(struct native_shortcut_tab) == 0xabcu, "chooser tab layout");

static const PilotUiNativeShortcuts *g_native_shortcuts;
static int (*g_native_shortcut_is_armed)(void);
static unsigned g_native_picker_tab = UINT32_MAX;
static unsigned g_native_picker_group = UINT32_MAX;
static int g_native_picker_slot = -1;
static int g_native_fn_visible;
static int g_native_shortcut_hooks;
static int g_native_fn_icon_ready;

static uint32_t native_shortcut_word(uintptr_t offset)
{
    uint32_t value;
    return g_api->memory_read(g_appfw_base + offset, &value, sizeof(value)) == PILOT_STATUS_OK
        ? value : UINT32_MAX;
}

static int native_custom_button_slot(uint32_t id)
{
    return id >= 0x2D0u && id <= 0x2D2u ? PILOT_UI_NATIVE_C1 + (int)(id - 0x2D0u) : -1;
}

static int native_shortcut_slot(void)
{
    if (!photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u))
        return -1;
    const uint32_t id = native_shortcut_word(NATIVE_CHOOSER_TARGET);
    const int custom = native_custom_button_slot(id);
    if (custom >= 0)
        return custom;
    return id >= 0x311u && id <= 0x31Cu ? (int)(id - 0x311u) : -1;
}

static const PilotUiNativeShortcuts *native_shortcut_ops(void)
{
    return __atomic_load_n(&g_native_shortcuts, __ATOMIC_ACQUIRE);
}

static int native_fn_visible(void)
{
    return __atomic_load_n(&g_native_fn_visible, __ATOMIC_ACQUIRE);
}

static int native_shortcut_group_selected(void)
{
    return g_native_picker_slot >= 0 && g_native_picker_slot == native_shortcut_slot() &&
        native_shortcut_word(NATIVE_CHOOSER_TAB) == g_native_picker_tab &&
        native_shortcut_word(NATIVE_CHOOSER_GROUP) == g_native_picker_group;
}

static const char *native_shortcut_label(uint32_t rid)
{
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    if (!ops)
        return NULL;
    if (rid == NATIVE_SHORTCUT_CATEGORY_RID)
        return camera_menu_language() == PILOT_UI_LANG_ZH ? "预拍摄" : "Pre-Capture";
    if (rid == NATIVE_PRECAP_TOGGLE_TITLE_RID ||
        (rid == NATIVE_UNASSIGNED_RID && native_shortcut_group_selected()))
        return camera_menu_language() == PILOT_UI_LANG_ZH ? "启用/停用预拍摄" : "Toggle Pre-Capture";
    if (native_fn_visible() && photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u)) {
        const uint32_t pos = native_shortcut_word(NATIVE_FN_CURSOR);
        if (pos < PILOT_UI_NATIVE_FN_COUNT && ops->is_assigned(pos)) {
            typedef uint32_t (*native_name_fn)(uint32_t);
            const uint32_t id = native_shortcut_word(NATIVE_CHOOSER_ITEM);
            if (id != UINT32_MAX && rid == ((native_name_fn)(g_appfw_base + 0x22DC040u))(id))
                return "Pre-Capture";
        }
    }
    return NULL;
}

static void add_native_shortcut_group(struct native_shortcut_table *table, int is_fn)
{
    if (!native_shortcut_ops() || !table)
        return;
    const int slot = native_shortcut_slot();
    if (slot < 0 || (slot < PILOT_UI_NATIVE_FN_COUNT) != is_fn)
        return;
    g_native_picker_slot = -1;
    if (table->tab_count != (is_fn ? 4u : 5u) || table->pages >= 40u)
        return;
    struct native_shortcut_tab *tab = &table->tabs[table->tab_count - 1u];
    if (!tab->count || tab->count >= 14u)
        return;
    struct native_shortcut_group *group = &tab->groups[tab->count];
    const struct native_shortcut_group *stock = &tab->groups[0];
    if (group->name != UINT32_MAX || group->count != 0u ||
        group->items[0].id != NATIVE_EMPTY_ITEM ||
        !stock->count || stock->count > 23u ||
        stock->items[stock->count - 1u].id != NATIVE_UNASSIGNED_ITEM)
        return;
    group->name = NATIVE_SHORTCUT_CATEGORY_RID;
    group->source_group = stock->source_group;
    group->count = 1u;
    group->items[0] = (struct native_shortcut_item){NATIVE_UNASSIGNED_ITEM, table->pages + 1u};
    g_native_picker_tab = table->tab_count - 1u;
    g_native_picker_group = tab->count;
    g_native_picker_slot = slot;
    ++tab->count;
    ++table->pages;
}

typedef uint64_t (*native_chooser_build_fn)(void *, uint32_t, struct native_shortcut_table *);

static uint64_t native_key_chooser(void *self, uint32_t mode, struct native_shortcut_table *table)
{
    uint64_t result = ((native_chooser_build_fn)(g_appfw_base + 0x22E178Cu))(self, mode, table);
    add_native_shortcut_group(table, 0);
    return result;
}

static uint64_t native_fn_chooser(void *self, uint32_t mode, struct native_shortcut_table *table)
{
    uint64_t result = ((native_chooser_build_fn)(g_appfw_base + 0x22E1AD4u))(self, mode, table);
    if (mode == 0x1Bu)
        add_native_shortcut_group(table, 1);
    return result;
}

static void native_shortcut_chooser_init(void *ctrl, const void *previous_screen)
{
    ((void (*)(void *, const void *))(g_appfw_base + NATIVE_CHOOSER_INIT))(ctrl, previous_screen);
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    const int slot = native_shortcut_slot();
    if (!ops || slot < 0 || slot != g_native_picker_slot ||
        native_shortcut_word(NATIVE_CHOOSER_LAYER) != 2u || !ops->is_assigned((uint32_t)slot))
        return;

    /* The stock selector initially points to the assignment stored by Sony.
     * Move its cursor to the module's single-item group using the same setters. */
    const uint32_t cursor[] = {g_native_picker_tab, g_native_picker_group, 0u};
    ((void (*)(void *, const uint32_t *))(g_appfw_base + NATIVE_CHOOSER_SET_CURSOR))(ctrl, cursor);
    ((void (*)(void *))(g_appfw_base + NATIVE_CHOOSER_REFRESH_ITEM))(ctrl);
}

static void native_shortcut_chooser_update(void *presenter, uint32_t flag)
{
    typedef void (*update_fn)(void *, uint32_t);
    ((update_fn)(g_appfw_base + NATIVE_CHOOSER_UPDATE))(presenter, flag);
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    const int slot = ops ? native_shortcut_slot() : -1;
    if (slot < 0 || slot != g_native_picker_slot || !ops->is_assigned((uint32_t)slot))
        return;

    const uint8_t *object = presenter;
    void *view = *(void *const *)(object + 8u);
    const uintptr_t *params = *(const uintptr_t *const *)(object + 16u);
    if (!view || !params)
        return;
    const uintptr_t *entry = params + NATIVE_CHOOSER_LIST_INDEX * 3u;
    const uintptr_t *type = *(const uintptr_t *const *)(g_appfw_base + NATIVE_CHOOSER_LIST_TYPE_GOT);
    if (!type || entry[0] != *type || !entry[2])
        return;

    /* The chooser paints three sets of seven rows. Its radio index is
     * relative to those rows, with the current group starting at seven. */
    uint32_t *marker = (uint32_t *)(entry[2] + NATIVE_CHOOSER_RADIO_OFF);
    const uint32_t wanted = native_shortcut_group_selected() ? NATIVE_CHOOSER_FIRST_CURRENT_ROW
        : NATIVE_CHOOSER_NO_RADIO;
    if (*marker != wanted) {
        *marker = wanted;
        const uintptr_t *vtable = *(const uintptr_t **)view;
        ((update_fn)vtable[4])(view, object[NATIVE_CHOOSER_UPDATE_FLAG_OFF]);
    }
}

static uint32_t native_shortcut_confirm(void *ctrl, void *ev)
{
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    const int slot = ops ? native_shortcut_slot() : -1;
    if (slot >= 0 && native_shortcut_word(NATIVE_CHOOSER_LAYER) == 2u) {
        if (native_shortcut_group_selected()) {
            if (native_shortcut_word(NATIVE_CHOOSER_ITEM) != NATIVE_UNASSIGNED_ITEM)
                return 1u;
            const PilotStatus status = ops->assign((uint32_t)slot, 1);
            if (status == PILOT_STATUS_OK) {
                /* Native picker exit, without committing the borrowed item. */
                ((void (*)(void *))(g_appfw_base + 0x29EFEF4u))(ctrl);
            }
            return 1u;
        }
        if (ops->is_assigned((uint32_t)slot) && ops->assign((uint32_t)slot, 0) != PILOT_STATUS_OK)
            return 1u;
    }
    return ((ctrl_event_fn)(g_appfw_base + 0x29F0AB4u))(ctrl, ev);
}

static uint32_t native_fn_confirm(void *ctrl, void *ev)
{
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    if (ops && photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u)) {
        const uint32_t slot = native_shortcut_word(NATIVE_FN_CURSOR);
        if (slot < PILOT_UI_NATIVE_FN_COUNT && ops->is_assigned(slot)) {
            (void)ops->toggle();
            return 1u;
        }
    }
    return ((ctrl_event_fn)(g_appfw_base + 0x294E774u))(ctrl, ev);
}

static void native_fn_enter(void *ctrl, void *ev)
{
    __atomic_store_n(&g_native_fn_visible, 1, __ATOMIC_RELEASE);
    ((void (*)(void *, void *))(g_appfw_base + 0x294F828u))(ctrl, ev);
}

static void native_fn_leave(void *ctrl, void *ev)
{
    __atomic_store_n(&g_native_fn_visible, 0, __ATOMIC_RELEASE);
    ((void (*)(void *, void *))(g_appfw_base + 0x294E55Cu))(ctrl, ev);
}

/* The still-photo Fn presenter stores one image parameter per bound tile.
 * Apply the resource IDs to the live view parameters after native preparation. */
static void native_fn_update(void *presenter, uint32_t flag)
{
    typedef void (*fn_update_fn)(void *, uint32_t);
    ((fn_update_fn)(g_appfw_base + NATIVE_FN_STILL_PRESENTER_UPDATE))(presenter, flag);
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    int (*is_armed)(void) = __atomic_load_n(&g_native_shortcut_is_armed, __ATOMIC_ACQUIRE);
    if (!ops || !is_armed || !native_fn_visible() || !photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u))
        return;

    uint8_t *const object = presenter;
    uintptr_t *const params = *(uintptr_t **)(object + 16u);
    void *view = *(void **)(object + 8u);
    const uintptr_t *type_ptr = *(const uintptr_t **)(g_appfw_base + NATIVE_FN_IMAGE_TYPE_PTR);
    if (!params || !view || !type_ptr)
        return;
    const uintptr_t *vtable = *(const uintptr_t **)view;
    if (!vtable || !vtable[4])
        return;
    const uintptr_t type = *type_ptr;
    const uint32_t *const layout = (const uint32_t *)(g_appfw_base + NATIVE_FN_ICON_LAYOUT);
    const uint32_t rid = is_armed() ? NATIVE_FN_PRECAP_ON_RID : NATIVE_FN_PRECAP_OFF_RID;
    int changed = 0;
    for (unsigned slot = 0; slot < PILOT_UI_NATIVE_FN_COUNT; ++slot) {
        if (!ops->is_assigned(slot))
            continue;
        const uintptr_t *entry = params + layout[slot * 2u] * 3u;
        if (entry[0] != type || !entry[2])
            continue;
        uint32_t *image_rid = (uint32_t *)(entry[2] + 52u);
        *image_rid = rid;
        changed = 1;
    }
    if (changed)
        ((fn_update_fn)vtable[4])(view, object[0x40B4u]);
}

/* Fn Menu Settings uses view_icon parameters and a separate still-slot
 * table. The shooting Fn popup uses view_image parameters instead. */
static void native_fn_settings_update(void *presenter, uint32_t flag)
{
    typedef void (*update_fn)(void *, uint32_t);
    ((update_fn)(g_appfw_base + NATIVE_FN_SETTINGS_UPDATE))(presenter, flag);
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    if (!ops)
        return;

    const uint8_t *const object = presenter;
    void *view = *(void *const *)(object + 8u);
    const uintptr_t *params = *(const uintptr_t *const *)(object + 16u);
    if (!view || !params)
        return;

    /* Each row lists the icon, follow-mode badge and controller item. */
    const uint32_t (*tiles)[3] = (const uint32_t (*)[3])(g_appfw_base + NATIVE_FN_SETTINGS_STILL_TILES);
    const uintptr_t icon_type = *(const uintptr_t *)(g_appfw_base + NATIVE_FN_SETTINGS_ICON_TYPE);
    const uintptr_t string_type = *(const uintptr_t *)(g_appfw_base + NATIVE_VIEW_STRING_TYPE);
    const uint32_t cursor = ((uint32_t (*)(const void *))(g_appfw_base + NATIVE_PRESENTER_CURSOR_ITEM))(
        object + NATIVE_FN_SETTINGS_CURSOR_OFF);
    int changed = 0;
    for (unsigned slot = 0; slot < PILOT_UI_NATIVE_FN_COUNT; ++slot) {
        if (!ops->is_assigned(slot))
            continue;
        const uintptr_t *icon = params + tiles[slot][0] * 3u;
        const uintptr_t *follow = params + tiles[slot][1] * 3u;
        if (icon[0] != icon_type || follow[0] != icon_type || !icon[2] || !follow[2])
            continue;
        *(uint32_t *)(icon[2] + 0x3cu) = NATIVE_FN_PRECAP_ON_RID;
        *(uint8_t *)(follow[2] + 0x2cu) = 0u;
        if (cursor == tiles[slot][2]) {
            const uintptr_t *title = params + NATIVE_FN_SETTINGS_STILL_TITLE * 3u;
            if (title[0] == string_type && title[2]) {
                *(uint32_t *)(title[2] + 0x30u) = NATIVE_PRECAP_TOGGLE_TITLE_RID;
                *(uint8_t *)(title[2] + 0x54u) = 0u;
            }
        }
        changed = 1;
    }
    if (changed) {
        const uintptr_t *vtable = *(const uintptr_t **)view;
        ((update_fn)vtable[4])(view, object[NATIVE_FN_SETTINGS_UPDATE_FLAG_OFF]);
    }
}

struct native_key_overview_page {
    uint32_t count;
    uint32_t row_resources[7];
    uint32_t buttons[7];
    uint32_t reserved[2];
};

struct native_key_overview_display {
    uint8_t header[0x138];
    struct native_key_overview_page current_page;
    struct native_key_overview_page previous_page;
    struct native_key_overview_page next_page;
    uint8_t footer[4];
};

_Static_assert(sizeof(struct native_key_overview_display) == 0x208u, "custom key display layout");

/* scr0034_1001 takes the row labels from the assigned stock action.
 * Keep the stock layout and use its ordered button IDs to show Pilot's assignment. */
static void native_key_overview_update(void *presenter, uint32_t flag)
{
    typedef void (*update_fn)(void *, uint32_t);
    typedef void (*describe_fn)(const uint32_t *, const void *, struct native_key_overview_display *);
    ((update_fn)(g_appfw_base + NATIVE_KEY_OVERVIEW_UPDATE))(presenter, flag);
    const PilotUiNativeShortcuts *ops = native_shortcut_ops();
    if (!ops)
        return;

    const uint8_t *const object = presenter;
    void *view = *(void *const *)(object + 8u);
    const uintptr_t *params = *(const uintptr_t *const *)(object + 16u);
    if (!view || !params)
        return;
    const uintptr_t *entry = params + NATIVE_KEY_OVERVIEW_PARAM_INDEX * 3u;
    const uintptr_t *type = *(const uintptr_t *const *)(g_appfw_base + NATIVE_KEY_OVERVIEW_PARAM_TYPE_GOT);
    if (!type || entry[0] != *type || !entry[2])
        return;

    const uint32_t selection[3] = {
        0u,
        *(const uint32_t *)(object + NATIVE_KEY_OVERVIEW_GROUP_OFF),
        *(const uint32_t *)(object + NATIVE_KEY_OVERVIEW_CURSOR_OFF),
    };
    struct native_key_overview_display display = { 0 };
    ((describe_fn)(g_appfw_base + NATIVE_KEY_OVERVIEW_DESCRIBE))(
        selection, (const void *)(g_appfw_base + NATIVE_KEY_OVERVIEW_TABLE), &display);

    uint8_t *const group = (uint8_t *)entry[2];
    uint32_t *const labels = (uint32_t *)(group + NATIVE_KEY_OVERVIEW_ROW_RIDS_OFF);
    const struct native_key_overview_page *pages[] = {
        &display.previous_page, &display.current_page, &display.next_page,
    };
    int changed = 0;
    for (uint32_t page = 0; page < sizeof(pages) / sizeof(pages[0]); ++page) {
        for (uint32_t row = 0; row < NATIVE_KEY_OVERVIEW_ROWS && row < pages[page]->count; ++row) {
            const int button = native_custom_button_slot(pages[page]->buttons[row]);
            if (button < 0 || !ops->is_assigned((uint32_t)button))
                continue;
            const uint32_t index = page * NATIVE_KEY_OVERVIEW_ROWS + row;
            labels[index] = NATIVE_PRECAP_TOGGLE_TITLE_RID;
            group[NATIVE_KEY_OVERVIEW_ROW_BADGE_OFF + index * NATIVE_KEY_OVERVIEW_ROW_BADGE_STRIDE] = 0u;
            changed = 1;
        }
    }
    if (changed) {
        const uintptr_t *vtable = *(const uintptr_t **)view;
        ((update_fn)vtable[4])(view, object[NATIVE_KEY_OVERVIEW_UPDATE_FLAG_OFF]);
    }
}

static void native_publish_display_update(uint32_t property)
{
    uintptr_t model_guard[2] = { 0u };
    ((void (*)(void *))(g_appfw_base + NATIVE_MODEL_LOCK))(model_guard);
    ((void (*)(uint32_t))(g_appfw_base + NATIVE_MODEL_MARK_CHANGED))(property);
    ((void (*)(void *))(g_appfw_base + NATIVE_MODEL_UNLOCK))(model_guard);
    ((void (*)(void *, uint32_t, void *))(g_appfw_base + NATIVE_MODEL_POST_UPDATE))(
        model_guard, 1u, NULL);
}

__attribute__((visibility("default")))
void pilot_ui_notify_fn_state_v1(void)
{
    if (g_native_fn_icon_ready && native_shortcut_ops() && native_fn_visible())
        native_publish_display_update(NATIVE_FN_PRESENTATION_PROPERTY);
}

static PilotStatus install_native_shortcut_hooks(void)
{
    if (!g_native_shortcut_hooks) {
        /* The option menu already publishes a copy of the accessor vtable. */
        uintptr_t accessor;
        if (g_api->memory_read(g_appfw_base + APPFW_GOT_ISNAV_TABLE,
                               &accessor, sizeof(accessor)) != PILOT_STATUS_OK ||
            accessor != (uintptr_t)g_accessor_vtable_buf)
            return PILOT_STATUS_UNSUPPORTED;
        uintptr_t *methods = g_accessor_vtable_buf + APPFW_ACCESSOR_HEADER_QWS;
        const size_t key_entry = 0x698u / sizeof(uintptr_t);
        const size_t fn_entry = 0x6A8u / sizeof(uintptr_t);
        if (methods[key_entry] != g_appfw_base + 0x22E178Cu ||
            methods[fn_entry] != g_appfw_base + 0x22E1AD4u)
            return PILOT_STATUS_UNSUPPORTED;
        const struct {
            uintptr_t slot, stock_offset, hook;
        } hooks[] = {
            {0x4ECFDB0u, 0x29F0AB4u, (uintptr_t)native_shortcut_confirm},
            {0x4D137D0u, NATIVE_CHOOSER_INIT, (uintptr_t)native_shortcut_chooser_init},
            {NATIVE_CHOOSER_UPDATE_SLOT, NATIVE_CHOOSER_UPDATE, (uintptr_t)native_shortcut_chooser_update},
            {0x4EE7880u, 0x294E774u, (uintptr_t)native_fn_confirm},
            {0x4CCE230u, 0x294F828u, (uintptr_t)native_fn_enter},
            {0x4CCE238u, 0x294E55Cu, (uintptr_t)native_fn_leave},
        };
        for (size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); ++i) {
            const PilotStatus status = patch_got_ptr(g_appfw_base + hooks[i].slot,
                g_appfw_base + hooks[i].stock_offset, hooks[i].hook);
            if (status != PILOT_STATUS_OK) {
                char message[96];
                snprintf(message, sizeof(message), "PILOT_NATIVE_SHORTCUTS hook=0x%lx rc=%d",
                         (unsigned long)hooks[i].slot, (int)status);
                ui_log(message);
                while (i > 0u) {
                    --i;
                    (void)patch_got_ptr(g_appfw_base + hooks[i].slot,
                        hooks[i].hook, g_appfw_base + hooks[i].stock_offset);
                }
                return status;
            }
        }
        __atomic_store_n(&methods[key_entry], (uintptr_t)native_key_chooser, __ATOMIC_RELEASE);
        __atomic_store_n(&methods[fn_entry], (uintptr_t)native_fn_chooser, __ATOMIC_RELEASE);
        g_native_shortcut_hooks = 1;
        g_native_fn_icon_ready = patch_got_ptr(g_appfw_base + NATIVE_FN_STILL_PRESENTER_UPDATE_SLOT,
            g_appfw_base + NATIVE_FN_STILL_PRESENTER_UPDATE, (uintptr_t)native_fn_update) == PILOT_STATUS_OK;
        if (patch_got_ptr(g_appfw_base + NATIVE_FN_SETTINGS_UPDATE_SLOT,
            g_appfw_base + NATIVE_FN_SETTINGS_UPDATE, (uintptr_t)native_fn_settings_update) != PILOT_STATUS_OK)
            ui_log("PILOT_NATIVE_SHORTCUTS Fn settings presenter unavailable");
        if (patch_got_ptr(g_appfw_base + NATIVE_KEY_OVERVIEW_UPDATE_SLOT,
            g_appfw_base + NATIVE_KEY_OVERVIEW_UPDATE, (uintptr_t)native_key_overview_update) != PILOT_STATUS_OK)
            ui_log("PILOT_NATIVE_SHORTCUTS custom key overview presenter unavailable");
        ui_log("PILOT_NATIVE_SHORTCUTS ready");
    }
    return PILOT_STATUS_OK;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_native_shortcuts_v2(const PilotUiNativeShortcuts *shortcuts,
                                             int (*is_armed)(void))
{
    if (shortcuts && (!g_native_shortcut_hooks || !shortcuts->assign ||
                      !shortcuts->is_assigned || !shortcuts->toggle))
        return PILOT_STATUS_UNSUPPORTED;
    __atomic_store_n(&g_native_shortcut_is_armed, shortcuts ? is_armed : NULL, __ATOMIC_RELEASE);
    __atomic_store_n(&g_native_shortcuts, shortcuts, __ATOMIC_RELEASE);
    return PILOT_STATUS_OK;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_native_shortcuts_v1(const PilotUiNativeShortcuts *shortcuts)
{
    return pilot_ui_set_native_shortcuts_v2(shortcuts, NULL);
}

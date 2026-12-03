/* ILCE-6700 2.00: inspect input events after receive, before native dispatch. */
#define APPFW_GOT_MSG_SOURCE           0x04F20248u
#define APPFW_SCREEN_LAYOUT_ACT        0x08D22FB4u
#define APPFW_MENU_OPEN_SET            0x08D2303Cu
#define APPFW_SYSTEM_MODE_SET          0x08D2E298u
#define APPFW_INPUT_MSG_SOURCE_RETURN 0x0190C3C0u
#define APPFW_INPUT_MSG_SOURCE_CALL    0x97F97FB9u
#define APPFW_SYSTEM_EVENT_SOURCE      0x00830128u
#define APPFW_UNASSIGNED_KEY           0xFFFFu

typedef uint32_t (*photo_key_source_fn)(const void *);
typedef unsigned int (*photo_key_size_fn)(const void *);

static pthread_mutex_t g_photo_key_lock = PTHREAD_MUTEX_INITIALIZER;
static photo_key_source_fn g_photo_key_source;
static photo_key_size_fn g_photo_key_size;
static uint32_t g_photo_key_code;
static uint32_t g_photo_key_held;
static int g_photo_key_hooked;
static PilotUiPhotoKeyFn g_photo_key_action;

static int photo_key_supported(uint32_t code)
{
    return code == PILOT_UI_PHOTO_KEY_C1 || code == PILOT_UI_PHOTO_KEY_C2 ||
           code == PILOT_UI_PHOTO_KEY_C3;
}

static int photo_key_property_is(uintptr_t offset, uint32_t expected)
{
    uint32_t value = 0;
    return g_api->memory_read(g_appfw_base + offset, &value, sizeof(value)) == PILOT_STATUS_OK &&
        value == expected;
}

static int photo_key_still_view(void)
{
    return photo_key_property_is(APPFW_SYSTEM_MODE_SET, 2u) &&
        photo_key_property_is(APPFW_SCREEN_LAYOUT_ACT, 0u) &&
        photo_key_property_is(APPFW_MENU_OPEN_SET, 0u);
}

static uint32_t photo_key_source(void *message)
{
    uint32_t source = g_photo_key_source(message);
    if ((uintptr_t)__builtin_return_address(0) != g_appfw_base + APPFW_INPUT_MSG_SOURCE_RETURN ||
        source == APPFW_SYSTEM_EVENT_SOURCE || !message || g_photo_key_size(message) != 32u)
        return source;
    uint32_t event[8];
    memcpy(event, message, sizeof(event));
    const uint32_t code = event[0];
    if (!photo_key_supported(code))
        return source;

    pthread_mutex_lock(&g_photo_key_lock);
    int consumed = g_photo_key_held == code;
    if (consumed && event[2] == 0u) {
        g_photo_key_held = 0u;
    } else if (!g_photo_key_held && code == g_photo_key_code && event[2] == 1u &&
               event[5] == 0u && g_photo_key_action && photo_key_still_view() &&
               g_photo_key_action()) {
        g_photo_key_held = code;
        consumed = 1;
    }
    pthread_mutex_unlock(&g_photo_key_lock);
    if (consumed) {
        /* Keep message ownership and routing with the native dispatcher. */
        const uint32_t unused_key = APPFW_UNASSIGNED_KEY;
        memcpy(message, &unused_key, sizeof(unused_key));
    }
    return source;
}

__attribute__((visibility("default")))
PilotStatus pilot_ui_set_photo_key_v1(uint32_t code, PilotUiPhotoKeyFn action)
{
    if (code != 0u && (!photo_key_supported(code) || !action))
        return PILOT_STATUS_INVALID_ARGUMENT;

    PilotStatus status = PILOT_STATUS_OK;
    pthread_mutex_lock(&g_photo_key_lock);
    if (!code && g_photo_key_hooked) {
        status = patch_got_ptr(g_appfw_base + APPFW_GOT_MSG_SOURCE,
                               (uintptr_t)photo_key_source,
                               (uintptr_t)g_photo_key_source);
        if (status == PILOT_STATUS_OK) {
            g_photo_key_hooked = 0;
            g_photo_key_held = 0;
        }
    } else if (code && !g_photo_key_hooked) {
        uintptr_t source_got = g_appfw_base + APPFW_GOT_MSG_SOURCE;
        uintptr_t stock = 0u;
        void *get_source = dlsym(RTLD_DEFAULT, "osal_get_msg_src");
        void *size = dlsym(RTLD_DEFAULT, "osal_msg_size");
        if (!g_api || !g_api->memory_read || !g_api->memory_patch || !g_appfw_base ||
            !get_source || !size ||
            !photo_key_property_is(APPFW_INPUT_MSG_SOURCE_RETURN - 4u, APPFW_INPUT_MSG_SOURCE_CALL) ||
            g_api->memory_read(source_got, &stock, sizeof(stock)) != PILOT_STATUS_OK ||
            stock != (uintptr_t)get_source) {
            status = PILOT_STATUS_UNSUPPORTED;
        } else {
            g_photo_key_source = (photo_key_source_fn)get_source;
            g_photo_key_size = (photo_key_size_fn)size;
            status = patch_got_ptr(source_got, stock, (uintptr_t)photo_key_source);
            g_photo_key_hooked = status == PILOT_STATUS_OK;
        }
    }
    if (status == PILOT_STATUS_OK) {
        g_photo_key_code = code;
        g_photo_key_action = action;
    }
    pthread_mutex_unlock(&g_photo_key_lock);
    return status;
}

#ifndef PILOT_UI_H
#define PILOT_UI_H

#include "pilot.h"

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

#ifndef RTLD_DEFAULT
#define RTLD_DEFAULT ((void *)0)
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define PILOT_UI_TEXT_SHOW_SYMBOL           "pilot_ui_text_show_v1"
#define PILOT_UI_TEXT_CLEAR_SYMBOL          "pilot_ui_text_clear_v1"
#define PILOT_UI_REGISTER_OPTIONS_SYMBOL    "pilot_ui_register_options_v1"
#define PILOT_UI_REGISTER_CHOICE_MASK       "pilot_ui_register_choice_mask_v1"
#define PILOT_UI_SHOW_BUSY_SYMBOL           "pilot_ui_show_busy_v1"
#define PILOT_UI_HIDE_BUSY_SYMBOL           "pilot_ui_hide_busy_v1"
#define PILOT_UI_SET_RID_OVERRIDE_SYMBOL    "pilot_ui_set_rid_override_v1"
#define PILOT_UI_GET_LANGUAGE_SYMBOL        "pilot_ui_get_language_v1"
#define PILOT_UI_SET_MODULE_DESC_SYMBOL     "pilot_ui_set_module_desc_v1"
#define PILOT_UI_REGISTER_OPT_HELP_SYMBOL   "pilot_ui_register_option_help_v1"
#define PILOT_UI_SET_MODULE_TITLE_SYMBOL    "pilot_ui_set_module_title_v1"
#define PILOT_UI_REGISTER_LANG_CB_SYMBOL    "pilot_ui_register_lang_cb_v1"
#define PILOT_UI_SET_PHOTO_KEY_SYMBOL       "pilot_ui_set_photo_key_v1"
#define PILOT_UI_SET_MEMORY_SAVED_SYMBOL   "pilot_ui_set_memory_saved_v1"
#define PILOT_UI_SET_NATIVE_SHORTCUTS_SYMBOL "pilot_ui_set_native_shortcuts_v1"
#define PILOT_UI_SET_NATIVE_SHORTCUTS_V2_SYMBOL "pilot_ui_set_native_shortcuts_v2"
#define PILOT_UI_NOTIFY_FN_STATE_SYMBOL "pilot_ui_notify_fn_state_v1"
#define PILOT_UI_SET_PRECAPTURE_STATUS_SYMBOL "pilot_ui_set_precapture_status_v1"
#define PILOT_UI_PRECAPTURE_ICON_READY_SYMBOL "pilot_ui_precapture_icon_ready_v1"
#define PILOT_PRECAP_PREPARE_DISABLE_SYMBOL "pilot_precapture_prepare_disable_v1"
#define PILOT_UI_PHOTO_KEY_C1               0x0066u
#define PILOT_UI_PHOTO_KEY_C2               0x70E7u
#define PILOT_UI_PHOTO_KEY_C3               0x70ECu

enum {
    PILOT_UI_LANG_EN = 0,
    PILOT_UI_LANG_ZH = 1
};

typedef enum {
    PILOT_UI_PAGE_LIST = 0,
    PILOT_UI_PAGE_DETAIL = 1
} PilotUiPageKind;

typedef enum {
    PILOT_UI_COMP_TEXT = 0,
    PILOT_UI_COMP_SUBMENU = 1,
    PILOT_UI_COMP_TOGGLE = 2,
    PILOT_UI_COMP_ACTION = 3
} PilotUiComponentKind;

typedef struct PilotUiPage PilotUiPage;

typedef struct PilotUiComponent {
    PilotUiComponentKind kind;
    const char *label;
    const char *value;
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
    const PilotUiPage *target_page;
    void (*on_select)(void *user);
    void *user;
} PilotUiComponent;

struct PilotUiPage {
    PilotUiPageKind kind;
    const char *title;
    const char *content;
    const PilotUiComponent *components;
    size_t component_count;
    const PilotUiPage *(*build_dynamic)(void *user);
    void *user_data;
};

typedef PilotStatus (*PilotUiTextShowFn)(const char *text, uint32_t duration_ms);
typedef PilotStatus (*PilotUiTextClearFn)(void);
typedef PilotStatus (*PilotUiShowBusyFn)(const char *text);
typedef PilotStatus (*PilotUiHideBusyFn)(void);
typedef PilotStatus (*PilotUiSetRidOverrideFn)(uint32_t rid, const char *text);
typedef int (*PilotUiGetLanguageFn)(void);
typedef PilotStatus (*PilotUiSetModuleDescFn)(const char *module_name,
                                              const char *desc);
typedef PilotStatus (*PilotUiSetModuleTitleFn)(const char *module_name,
                                               const char *title);
typedef void (*PilotUiLangChangeCb)(int lang, void *user);
typedef PilotStatus (*PilotUiRegisterLangCbFn)(const char *module_name,
                                               PilotUiLangChangeCb cb,
                                               void *user);
typedef int (*PilotUiPhotoKeyFn)(void);
typedef PilotStatus (*PilotUiSetPhotoKeyFn)(uint32_t code, PilotUiPhotoKeyFn action);
typedef void (*PilotUiMemorySavedFn)(uint32_t slot);
typedef PilotStatus (*PilotUiSetMemorySavedFn)(PilotUiMemorySavedFn action);
typedef PilotStatus (*PilotPrecapPrepareDisableFn)(void);

enum {
    PILOT_PRECAPTURE_HIDDEN = 0,
    PILOT_PRECAPTURE_STANDBY,
    PILOT_PRECAPTURE_BUFFERING,
    PILOT_PRECAPTURE_RECORDING,
};
typedef PilotStatus (*PilotUiSetPrecaptureStatusFn)(int status);

enum {
    PILOT_UI_NATIVE_FN_COUNT = 12,
    PILOT_UI_NATIVE_C1 = 12,
    PILOT_UI_NATIVE_C2 = 13,
    PILOT_UI_NATIVE_C3 = 14
};

typedef struct {
    int (*is_assigned)(uint32_t slot);
    PilotStatus (*assign)(uint32_t slot, int enabled);
    PilotUiPhotoKeyFn toggle;
} PilotUiNativeShortcuts;
typedef PilotStatus (*PilotUiSetNativeShortcutsFn)(const PilotUiNativeShortcuts *shortcuts);
typedef PilotStatus (*PilotUiSetNativeShortcutsV2Fn)(const PilotUiNativeShortcuts *shortcuts,
                                                     int (*is_armed)(void));

typedef enum {
    PILOT_UI_OPT_BOOL = 0,
    PILOT_UI_OPT_ENUM = 1,
    PILOT_UI_OPT_ACTION = 2,
    PILOT_UI_OPT_CYCLE = 3
} PilotUiOptionKind;

typedef struct PilotUiOption {
    const char *label;
    PilotUiOptionKind kind;
    int32_t value;
    const char *const *choices;
    size_t choice_count;
    const char *action_text;
    void (*on_change)(struct PilotUiOption *opt, void *user);
    void *user;
} PilotUiOption;

typedef struct PilotUiOptionHelp {
    const char *desc;                /* Option guide shown via [?] in 0x293 (and fallback in 0x2A7) */
    const char *const *choice_descs; /* Optional per-choice guide (BOOL: [0]=On, [1]=Off; ENUM: 0..N-1) */
    size_t choice_desc_count;
    const char *extra_hint;          /* Optional short footer hint shown in 0x222 guide */
} PilotUiOptionHelp;

typedef PilotStatus (*PilotUiRegisterOptionsFn)(const char *module_name,
                                                PilotUiOption *options,
                                                size_t option_count);
typedef PilotStatus (*PilotUiRegisterOptionHelpFn)(const char *module_name,
                                                   const PilotUiOptionHelp *helps,
                                                   size_t help_count);
typedef uint32_t (*PilotUiChoiceMaskFn)(size_t option_index);
typedef PilotStatus (*PilotUiRegisterChoiceMaskFn)(const char *module_name, PilotUiChoiceMaskFn mask);

static inline PilotStatus pilot_ui_show_text(const char *text, uint32_t duration_ms)
{
    if (!text || !text[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiTextShowFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_TEXT_SHOW_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(text, duration_ms);
}

static inline PilotStatus pilot_ui_clear_text(void)
{
    union {
        void *object;
        PilotUiTextClearFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_TEXT_CLEAR_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function();
}

static inline PilotStatus pilot_ui_register_options(const char *module_name,
                                                    PilotUiOption *options,
                                                    size_t option_count)
{
    if (!module_name || !module_name[0] || (!options && option_count))
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiRegisterOptionsFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTER_OPTIONS_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, options, option_count);
}

static inline PilotStatus pilot_ui_register_option_help(const char *module_name,
                                                        const PilotUiOptionHelp *helps,
                                                        size_t help_count)
{
    if (!module_name || !module_name[0] || (!helps && help_count))
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiRegisterOptionHelpFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTER_OPT_HELP_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, helps, help_count);
}

static inline PilotStatus pilot_ui_show_busy(const char *text)
{
    if (!text || !text[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiShowBusyFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SHOW_BUSY_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(text);
}

static inline PilotStatus pilot_ui_hide_busy(void)
{
    union {
        void *object;
        PilotUiHideBusyFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_HIDE_BUSY_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function();
}

static inline PilotStatus pilot_ui_set_rid_override(uint32_t rid, const char *text)
{
    if (rid == 0u)
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiSetRidOverrideFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SET_RID_OVERRIDE_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(rid, text);
}

static inline int pilot_ui_get_language(void)
{
    union {
        void *object;
        PilotUiGetLanguageFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_GET_LANGUAGE_SYMBOL);
    if (!resolved.object)
        return PILOT_UI_LANG_EN;
    return resolved.function();
}

static inline PilotStatus pilot_ui_set_module_desc(const char *module_name,
                                                   const char *desc)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiSetModuleDescFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SET_MODULE_DESC_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, desc);
}

static inline PilotStatus pilot_ui_set_module_title(const char *module_name,
                                                    const char *title)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiSetModuleTitleFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_SET_MODULE_TITLE_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, title);
}

static inline PilotStatus pilot_ui_register_lang_cb(const char *module_name,
                                                    PilotUiLangChangeCb cb,
                                                    void *user)
{
    if (!module_name || !module_name[0])
        return PILOT_STATUS_INVALID_ARGUMENT;
    union {
        void *object;
        PilotUiRegisterLangCbFn function;
    } resolved;
    resolved.object = dlsym(RTLD_DEFAULT, PILOT_UI_REGISTER_LANG_CB_SYMBOL);
    if (!resolved.object)
        return PILOT_STATUS_NOT_FOUND;
    return resolved.function(module_name, cb, user);
}

#ifdef __cplusplus
}
#endif

#endif

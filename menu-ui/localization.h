#ifndef PILOT_MENU_UI_LOCALIZATION_H
#define PILOT_MENU_UI_LOCALIZATION_H

#include <stddef.h>
#include <string.h>

typedef enum {
    PILOT_LANG_EN = 0,
    PILOT_LANG_ZH = 1,
    PILOT_LANG_COUNT = 2
} PilotMenuLang;

typedef enum {
    PILOT_LANG_MODE_AUTO = 0,
    PILOT_LANG_MODE_EN = 1,
    PILOT_LANG_MODE_ZH = 2,
    PILOT_LANG_MODE_COUNT = 3
} PilotMenuLangMode;

typedef struct PilotMenuStrings {
    const char *version_title;
    const char *version_help;
    const char *pilot_menu_help;
    const char *status_fmt;
    const char *status_enabled;
    const char *status_disabled;
    const char *no_description;
    const char *module_toggle_fmt;
    const char *toggle_on;
    const char *toggle_off;
    const char *module_info_switch;
    const char *module_info_help;
    const char *module_root_help;
    const char *option_default;
    const char *action_default;
    const char *lang_option_label;
    const char *lang_option_help;
    const char *lang_extra_hint;
    const char *lang_choices[PILOT_LANG_MODE_COUNT];
    const char *lang_choice_helps[PILOT_LANG_MODE_COUNT];
    const char *menu_ui_title;
    const char *menu_ui_desc;
    const char *busy_default;
} PilotMenuStrings;

static const char *const k_pilot_lang_codes[PILOT_LANG_COUNT] = {
    "en",
    "zh",
};

static const char *const k_pilot_lang_mode_codes[PILOT_LANG_MODE_COUNT] = {
    "auto",
    "en",
    "zh",
};

static const PilotMenuStrings k_pilot_menu_strings[PILOT_LANG_COUNT] = {
    [PILOT_LANG_EN] = {
        .version_title      = "Pilot Version",
        .version_help       = "Displays the installed Pilot framework version and basic information.",
        .pilot_menu_help    = "Manage Pilot camera modules and their settings. Press [?] on any item to view its guide.",
        .status_fmt         = "Status: %s\nPath: %c:/pilot/%.63s",
        .status_enabled     = "Enabled",
        .status_disabled    = "Disabled",
        .no_description     = "No description available.",
        .module_toggle_fmt  = "Load at Boot: %s",
        .toggle_on          = "On",
        .toggle_off         = "Off",
        .module_info_switch = "Module Info & Switch",
        .module_info_help   = "View module overview, version, and enable/disable loading this module on camera startup.",
        .module_root_help   = "Open this module's settings. Press [?] inside to read help for each option.",
        .option_default     = "Option",
        .action_default     = "Run",
        .lang_option_label  = "Language",
        .lang_option_help   = "Select display language for Pilot menus.\nBy default, it automatically matches the camera system language (Simplified Chinese or English).",
        .lang_extra_hint    = "Auto follows camera language without reboot.",
        .lang_choices       = {
            "Auto (Camera)",
            "English",
            "简体中文",
        },
        .lang_choice_helps  = {
            "Matches the camera system language.\nUses Simplified Chinese when set to 简体中文, and English for other languages.",
            "Always display Pilot menus in English, regardless of camera system language.",
            "Always display Pilot menus in Simplified Chinese (简体中文), regardless of camera system language.",
        },
        .menu_ui_title      = "Pilot Menu UI",
        .menu_ui_desc       = "Native menu framework for Pilot modules.\nAuto-matches camera language and adds\n[?] In-Camera Guide for menu items.",
        .busy_default       = "Processing...",
    },
    [PILOT_LANG_ZH] = {
        .version_title      = "Pilot 版本",
        .version_help       = "查看当前安装的 Pilot 框架版本及基础信息。",
        .pilot_menu_help    = "管理 Pilot 扩展模块与各项拍摄设置。高亮任意项目按 [?]（删除键）可查看详细说明。",
        .status_fmt         = "状态: %s\n路径: %c:/pilot/%.63s",
        .status_enabled     = "已启用",
        .status_disabled    = "已停用",
        .no_description     = "暂无说明。",
        .module_toggle_fmt  = "开机自动加载: %s",
        .toggle_on          = "开",
        .toggle_off         = "关",
        .module_info_switch = "模块信息与开关",
        .module_info_help   = "查看模块总览与版本信息，并控制相机开机时是否自动加载本模块。",
        .module_root_help   = "进入此模块的设置菜单。进入后按 [?]（删除键）可查看每项详细说明。",
        .option_default     = "选项",
        .action_default     = "执行",
        .lang_option_label  = "菜单语言",
        .lang_option_help   = "选择 Pilot 菜单显示语言。\n默认「跟随相机」，会自动匹配相机系统语言（支持简体中文和英文，无需重启）。",
        .lang_extra_hint    = "选择「跟随相机」会随系统语言实时切换。",
        .lang_choices       = {
            "跟随相机",
            "English",
            "简体中文",
        },
        .lang_choice_helps  = {
            "自动匹配相机系统语言。\n相机设为「简体中文」时显示中文，设为其他语言时显示英文，切换后即时生效。",
            "始终以英文 (English) 显示 Pilot 菜单，不受相机系统语言影响。",
            "始终以简体中文显示 Pilot 菜单，不受相机系统语言影响。",
        },
        .menu_ui_title      = "Pilot 菜单界面",
        .menu_ui_desc       = "Pilot 模块原生菜单框架。\n自动跟随相机系统语言，\n按 [?] 可查看各项说明指南。",
        .busy_default       = "处理中...",
    },
};

static inline const PilotMenuStrings *pilot_menu_get_strings(PilotMenuLang lang)
{
    size_t idx = ((size_t)lang < (size_t)PILOT_LANG_COUNT) ? (size_t)lang : 0u;
    return &k_pilot_menu_strings[idx];
}

static inline int pilot_menu_parse_lang_mode(const char *val, PilotMenuLangMode *out)
{
    if (!val || !out)
        return 0;
    if (strncmp(val, "auto", 4) == 0) {
        *out = PILOT_LANG_MODE_AUTO;
        return 1;
    }
    if (strncmp(val, "zh", 2) == 0 || val[0] == '1') {
        *out = PILOT_LANG_MODE_ZH;
        return 1;
    }
    if (strncmp(val, "en", 2) == 0 || val[0] == '0') {
        *out = PILOT_LANG_MODE_EN;
        return 1;
    }
    return 0;
}

#endif

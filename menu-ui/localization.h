#ifndef PILOT_MENU_UI_LOCALIZATION_H
#define PILOT_MENU_UI_LOCALIZATION_H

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
    const char *menu_ui_title;
    const char *menu_ui_desc;
    const char *busy_default;
} PilotMenuStrings;

static const PilotMenuStrings k_pilot_menu_strings[2] = {
    [PILOT_UI_LANG_EN] = {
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
        .menu_ui_title      = "Pilot Menu UI",
        .menu_ui_desc       = "Pilot menus and [?] help.",
        .busy_default       = "Processing...",
    },
    [PILOT_UI_LANG_ZH] = {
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
        .menu_ui_title      = "Pilot 菜单界面",
        .menu_ui_desc       = "Pilot 模块原生菜单框架。\n自动跟随相机系统语言，\n按 [?] 可查看各项说明指南。",
        .busy_default       = "处理中...",
    },
};

#endif

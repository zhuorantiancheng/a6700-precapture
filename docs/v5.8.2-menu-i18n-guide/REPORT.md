# Sony ILCE-6700（Ver.2.00）预拍摄菜单精简、机身内说明指南、双语自动匹配与 RAW 缓存 4 档验收报告（v5.8.2）

- **交付版本**：`v5.8.2-menu-i18n-guide`（在 `v5.8.1` 基础上，于 `Balanced (4)` 之下新增 **`激进 (2 张)` / `Max (2 Slots)`** 并将 **`RAW 缓存预留 / RAW Headroom`** 放回主菜单第 4 行，形成一屏 6 行零滚动菜单）
- **日期**：2026-12-03
- **适用固件**：Sony ILCE-6700（α6700）Ver.2.00（已装 Pilot v0.2.x AP 底座 + CP UIPC v4 底座 `0x004A7E52` / `0x00C12D68`）
- **实机与仿真边界声明**：
  - **已实证完成**：菜单框架扩展、自动读取 `appFw.so` 系统语言（`0x05EA`）、简体中文（`0x19`）与英文（`0x00`）双语实时切换、原厂 `[垃圾桶 ?]` 机身内指南弹窗（`0x221`/`0x222`）、模块详情页（`0x1C3`）、一屏 6 行零滚动主菜单（含 `RAW 缓存预留` 4 档及 **`激进 (2 张)`** 与单独保留的 `调试采集 / Collect Mode`）以及“秒数在前、张数在后”的统一 9 档预拍范围，均已通过 **37/37 ASan+UBSan 宿主单测**、**真 α6700 Linux 4.9.337 内核 QEMU 冒烟**，以及 **QEMU 完整 α6700 `appFw.so` + `pilot.so` 真机界面双语全链路截屏（English 24 帧 + 简体中文 24 帧）**。
  - **待实机复测**：底层 CP 钩子 `cp_hooks_a6700.bin`（`1,208 B`）与 `v5.7.4` 逐字节一致（其 `headroom_u = weight * max(OFF_RAW_HEADROOM, 2)` 逻辑原生支持 `2` 张档位，88/88 Unicorn + 44/44 CP+`appFw` PASS，基于 `v5.7.3` 真机多批长稳 0 冻机基线），本版 **`v5.8.2` 尚未在实体相机插卡复测连拍拍摄与激进 2 张档位实拍**。

---

## 一、优化目标与交付概览

针对原有预拍摄菜单偏研发调试（9 项需翻页、术语晦涩、纯英文、缺少机身内说明）的痛点，经历 `v5.8.0` 精简框架与 `v5.8.1` 预拍范围排序优化后，本次 `v5.8.2` 进一步完成以下交付：

1. **一屏 6 行零滚动菜单：5 项设置 + 1 项模块信息入口**
   - 合并原 `Limit Mode`（张数/时长模式）与 `Pre-Shoot Time`（时长）为单一直观的 **`预拍范围 / Pre-Shoot Range`**（9 档：**6 个秒数 `0.1s`..`1.0s` 在前，3 个张数 `5/10/15 张` 在后**，默认 `5 张 (推荐)`）；
   - 重新将 **`RAW 缓存预留 / RAW Headroom`** 放回主菜单第 4 行，并在原 `Strict (8)` / `Safe (6)` / `Balanced (4)` 之下新增 **`激进 (2 张)` / `Max (2 Slots)`**，按 `8 -> 6(推荐) -> 4 -> 2` 单调排序，开启预拍摄期间支持即时热更新；
   - 单独保留第 5 行 **`调试采集 / Collect Mode`** 开关（运行期只读记录 `precap_trace.txt` 至 SD 卡、0 写入相机内存、开机默认关），方便实机直接开关采集多批与回放门控调试日志；
   - 继续将高风险/研发排障向的 3 项开关（`Unhook CP RAM`、`Report PLAY Block`、`Reboot Recovery`）移出日常菜单，改为关闭空闲后自动卸载与 `SAFE_STOP` 机制承接。
2. **接入 Sony 原厂 `[垃圾桶 ?]` 机身内指南弹窗（`0x221` / `0x222`）+ 详情总览（`0x1C3`）**
   - 在 Pilot 根菜单、预拍摄主菜单（`0x293`）与任意备选项选择器（`0x2A7`）中，高亮任意行按机身 **`[删除 ?]`** 键即可打开原厂黑底橙标指南弹窗，逐项及逐档说明用途、前提条件、容量效果与风险提示，按中键（确定）关闭且光标稳停原行。
3. **自动跟随相机系统语言（简体中文 / English）**
   - 只读解码 `appFw.so` 系统语言属性 `0x05EA`（getter `0x02F79714` → `.bss` `0x08D38A0C`）：相机语言为简体中文（`0x19`）时自动显示简体中文，为英文（`0x00`）或其他语言时自动显示英文；切换相机语言无需重启即时同步；同时在 `Pilot 菜单界面 -> 菜单语言` 提供手动锁定入口（`跟随相机 / English / 简体中文`）。

---

## 二、菜单结构与双档位设计对照

### 2.1 菜单项变更总表（9 项 → 一屏 5+1 项）

| 原菜单项（v5.7.4，共 9 项） | 现菜单项（v5.8.2，共 5+1 项，一屏 6 行） | 处理方式与原因 |
|---|---|---|
| `Pre-Capture` | **`预拍摄`** / **`Pre-Capture`** | 保留第 1 行核心总开关（`关 / 开`），新增 `0x221` 项说明与 `开`/`关` 各自 `0x222` 备选项指南。 |
| `Limit Mode` + `Pre-Shoot Time` | **`预拍范围`** / **`Pre-Shoot Range`** | **二合一合并**为统一 9 档，**秒数在前（`0.1..1.0 秒`）、张数在后（`5 张 (推荐)/10 张/15 张`）**，默认仍选 `5 张 (推荐)`；每档均有专属指南。 |
| `Start Trigger` | **`触发方式`** / **`Start Trigger`** | 保留第 3 行（`半按快门` / `AF-ON 键` / `半按 / AF-ON`），补全三种习惯场景指南。 |
| `RAW Headroom` *(v5.8.0/v5.8.1 隐藏)* | **`RAW 缓存预留`** / **`RAW Headroom`** | **重新放回第 4 行并升级为 4 档**：由原 3 档扩充至 **`8 / 6(推荐) / 4 / 2 张`** 单调排列，新增 **`激进 (2 张)` / `Max (2 Slots)`**，配全量项指南与逐档指南及风险说明，支持武装态热更新。 |
| `Collect Mode` | **`调试采集`** / **`Collect Mode`** | 保留于第 5 行（运行期只读开关，开机默认关），支持实机开启后台只读采样线程写入 `precap_trace.txt`。 |
| *(框架内置详情入口)* | **`模块信息与开关`** / **`Module Info & Switch`** | 固定第 6 行（正满一屏 `1/1` 无滚动条），进入 `0x1C3` 模块详情页（展示版本、简介与开机自动加载开关）。 |
| `Unhook CP RAM` | *(移出日常菜单，改为关闭自动卸载)* | 切回 `预拍摄 = 关` 并在管线空闲后自动全量恢复原厂 CP 字节与状态区，不再需要人工补点。 |
| `Report PLAY Block` | *(移出日常菜单)* | 历史回放排障只读工具（`v5.7.3` 起机身回放已彻底通关）。 |
| `Reboot Recovery` | *(移出日常菜单)* | 仅保留于安全文档与 `SAFE_STOP` 急停机制中。 |

### 2.2 统一 `预拍范围 / Pre-Shoot Range` 底层映射与兼容（秒数在前、张数在后）

| 索引 | 菜单档位（中 / 英） | 内部模式 | CP `G+0xF2` (`mode`) | CP `G+0xF3` (`val`) | 推荐场景 |
|---|---|---|---|---|---|
| `0` | `0.1 秒` / `0.1 sec` | 时长模式 | `0x01` | `10` (100 ms) | 极低缓存，快速反应抓拍 |
| `1` | `0.2 秒` / `0.2 sec` | 时长模式 | `0x01` | `20` (200 ms) | 较轻负载，短时预判 |
| `2` | `0.3 秒` / `0.3 sec` | 时长模式 | `0x01` | `30` (300 ms) | 均衡时间窗口 |
| `3` | `0.5 秒` / `0.5 sec` | 时长模式 | `0x01` | `50` (500 ms) | 经典半秒窗口 |
| `4` | `0.8 秒` / `0.8 sec` | 时长模式 | `0x01` | `80` (800 ms) | 较长窗口，拍后需等写卡 |
| `5` | `1.0 秒` / `1.0 sec` | 时长模式 | `0x01` | `100` (1000 ms) | 最长窗口，建议配 JPEG 或中低速连拍 |
| `6` *(默认)* | `5 张 (推荐)` / `5 Frames (Rec.)` | 张数模式 | `0x00` | `5` | 日常 RAW + JPEG 最稳妥，缓存余量充足 |
| `7` | `10 张` / `10 Frames` | 张数模式 | `0x00` | `10` | 运动、鸟类等较长回溯窗口 |
| `8` | `15 张` / `15 Frames` | 张数模式 | `0x00` | `15` | 高缓存占用，适合 JPEG 或高速卡 |

- **旧配置无缝兼容**：加载旧 schema-4 `config.json` 时自动将 `limit_mode` + `pre_shoot_ms` 映射到对应的统一范围索引（如默认 `limit_mode_idx=0` 自动停在索引 `6`），并在开启预拍摄期间支持即时热更新（直播写入 CP `G+0xF2/F3`，不重置在途令牌）。

### 2.3 新增 `RAW 缓存预留 / RAW Headroom` 4 档设计与 `config.json` 兼容

底层汇编 [`cp_hooks_a6700.S`](https://github.com/zhuorantiancheng/a6700-precapture/blob/v5.8.2/stage4-cp-hooks/cp_hooks_a6700.S#L485) 原生计算 `headroom_u = weight * max(OFF_RAW_HEADROOM, 2)`，因此 `2` 张安全下限可直接沿用原 `1,208 B` CP 钩子、无需修改汇编；控制器通过菜单/配置索引双向映射保持 `config.json` 向后兼容：

| 菜单排序 (`0x2A7`) | 菜单文案（中 / 英） | `config.json` `headroom_idx` | CP `OFF_RAW_HEADROOM` (`+0x08`) | 压缩 RAW 可用预拍估算 & 适用提示 |
|---|---|---|---|---|
| `0` | `保守 (8 张)` / `Strict (8)` | `2` *(原语义保留)* | `8u` | 余量最大、最抗卡顿；适合高速连续点射（仅作用于 RAW）。 |
| `1` *(默认)* | `安全 (6 张/推荐)` / `Safe (6, Rec.)` | `0` *(原语义保留)* | `6u` | 默认推荐档；稳定防卡与可预拍张数最均衡。 |
| `2` | `均衡 (4 张)` / `Balanced (4)` | `1` *(原语义保留)* | `4u` | 可比安全档多保留约 2 张 RAW 预拍；高速连续点射时写卡余量收窄。 |
| `3` *(新增)* | **`激进 (2 张)`** / **`Max (2 Slots)`** | **`3` *(新增追加)*** | **`2u`** | 仅保留 CP 最低安全底线 2 槽，约可容纳 8–9 张 RAW（适配 0.8s 窗口）；连续高频猛拍存在写卡卡顿风险。纯 JPEG 完全不生效。 |

---

## 三、核心技术实现

### 3.1 只读自动跟随相机语言（`0x05EA`）

- 在 `appFw.so`（ILCE-6700 Ver.2.00）中定位系统语言只读属性 `0x05EA`（`setting_language`），其 getter 位于 `0x02F79714`：通过反解其 AArch64 `ADRP + ADD/LDR` 指令动态计算出运行期状态槽偏移 **`0x08D38A0C`**（启动日志实证：`PILOT_UI_CAM_LANG_ADDR off=0x8d38a0c decoded=1`），并保留硬编码回退偏移与边界检查。
- 严格只读访问（0 写入 `appFw.so`）：读取 `uint32_t` 值，`0x19u` 映射为 `PILOT_LANG_ZH`（简体中文），其余值（含 `0x00u` 英文、日文等）默认映射为 `PILOT_LANG_EN`（英文）。
- 在进入 Pilot 菜单、刷新文本或用户切换 `菜单语言`（`auto` / `en` / `zh`）时实时同步语言，并通过 `pilot_ui_register_lang_cb_v1` 回调通知控制器切换双语菜单标题、项名、备选项、指南文本与实时 Toast 提示；同时确保 `stage4_log.txt` 与 `precap_trace.txt` 严格保持纯英文 ASCII。

### 3.2 Sony 原厂 `[垃圾桶 ?]` 机身内指南弹窗（`0x221` / `0x222`）

- **列表页 `0x293` → 指南弹窗 `0x221`**：Hook `0x293` 的 `[?]` 键处理器 GOT（`0x4EA4290` → `0x29EAE70`），当焦点位于 Pilot 菜单组 `0x535` 内时，解析当前高亮项（支持 Pilot 根列表、5 个控制器子菜单选项及 `模块信息与开关`），将标题与正文填入动态 RID 覆盖槽，调用原生屏幕跳转打开 `0x221`（启动日志：`PILOT_UI_293_GUIDE_READY screen=0x221`）。
- **选择器 `0x2A7` → 备选项指南弹窗 `0x222`**：Hook `0x2A7` 选择器的 `[?]` 指南路径，支持为每一个单选备选项（包括 9 档预拍范围、3 档触发方式、**4 档 RAW 缓存预留**以及布尔开/关选项）显示独立橙色标题、专属说明正文与底部使用提示行（启动日志：`PILOT_UI_2A7_GUIDE_READY screen=0x222`）。
- **真机排版安全线实测打磨**：
  - `0x1C3` 模块详情页不会自动折行，实测安全行宽为中文 ≤ 18 全角字/行、英文 ≤ 44 字符/行、最多 3 行；
  - `0x221` / `0x222` 指南弹窗由 Sony UI 引擎自动按词折行（中文约 19 全角字/行、英文约 41 字符/行），句内不加冗余硬换行，杜绝孤立单词行与右边界裁切。

### 3.3 `Collect Mode / 调试采集` 与 `RAW Headroom` 实机交互

- `Collect Mode / 调试采集`：延续连续只读遥测后台线程（`pthread_create(..., PTHREAD_CREATE_DETACHED)`），开机默认关、不写入 `config.json`，开关切换仅记录与落盘 `precap_trace.txt`（`[COLLECT_DONE]` / `[GROUP_CMP]` / `[VERDICT]`），对相机内存严格只读。
- `RAW Headroom / RAW 缓存预留`：选单改用 `headroom_menu_idx_from_cfg()` / `headroom_cfg_idx_from_menu()` 做显示顺序与持久索引解耦，释放 `on_headroom_change()` 至真机编译并支持双语 Toast（`RAW 缓存预留：%s` / `RAW Headroom: %s`）与武装态热更新 `apply_if_currently_armed`。

### 3.4 `pilot_menu_ui.so` 稳定导出 API

沿用无修改的 `pilot_menu_ui.so`（共 14 个稳定导出符号、仅依赖 `libpthread/libdl/libc`、`GLIBC_2.17`、0 TEXTREL），包含：
- `pilot_ui_get_language_v1`
- `pilot_ui_register_lang_cb_v1`
- `pilot_ui_register_option_help_v1`
- `pilot_ui_set_module_title_v1`

---

## 四、验证结果总览

| 验证项 | 命令 / 环境 | 结果 | 关键证据 |
|---|---|---|---|
| **宿主单元与故障注入测试** | `pilot-precapture/stage4-precapture/build.sh`（ASan + UBSan） | **37/37 PASS** | 涵盖 T1–T34（含 T10 校验 2 槽写入 `state[0x08]==2u` 与 `headroom_idx=3`）+ T35（5 项菜单、9 档范围与全 4 档 headroom `8/6/4/2` 双向映射及持久化重读）+ T36（`0x05EA` 解码与实时切换）+ T37（5+1 菜单、EN/ZH 全量指南与 Toast、纯 ASCII 日志断言） |
| **AArch64 ELF ABI 核验** | `readelf -d / --version-info / --dyn-syms` | **PASS** | `pilot_menu_ui.so`（`147,152 B`）与 `pilot_precapture_ctrl.so`（`140,384 B`）最高版本 `GLIBC_2.17`（≤ α6700 glibc 2.25），0 TEXTREL，控制器仅导出 `pilot_module_init` |
| **真 α6700 内核 QEMU 冒烟** | `pilot-precapture/stage4-precapture/run_qemu_smoke.sh`（Linux `4.9.337-scel+`） | **PASS** | `UI_REGISTERED: 5 options + guides`，`SUMMARY init=1 ui_reg=1 lock=1 boot_writes=0 boot_patches=0`，`STAGE4_QEMU_REAL_KERNEL_PASS` |
| **CP 钩子一致性核验** | `cp_hooks_a6700.bin` SHA-256 比对 | **100% 一致** | `1,208 B`，SHA-256 `d67cc501c4f2bde09713ede72d1d789b62dcdde71effb1b72aac91d33adfe681`，沿用 `v5.7.4`（88/88 Unicorn + 44/44 CP+`appFw` PASS） |
| **QEMU 真机双语全菜单截屏** | 完整 α6700 `appFw.so` + `pilot.so` + 最终 `v5.8.2` 双 `.so` | **EN 24 帧 + ZH 24 帧 PASS** | `PILOT_UI_READY ... guide=0x221+0x222 lang=auto-0x5ea`、`PILOT_UI_LANG_SYNC mode=auto cam=0x19 lang=zh`、`count=5`；6 行一屏无滚动、4 档 headroom `8/6/4/2` 与全部新指南截屏真图核验通过 |

---

## 五、QEMU 真机双语截屏对照（v5.8.2）

以下截屏均来自最终发布的 `v5.8.2` 二进制在 QEMU 完整 α6700 固件中实时抓取（640×480 原生 OSD 导出，已归档于同目录 `screenshots/zh/` 与 `screenshots/en/`）：

| 界面 / 交互场景 | 简体中文（相机语言 `0x19` 自动匹配） | 英文（相机语言 `0x00` 自动匹配） |
|---|---|---|
| **Pilot 根菜单（`0x293`）** | ![Pilot 根菜单-中文](screenshots/zh/10_pilot_root_293.png) | ![Pilot Root-EN](screenshots/en/10_pilot_root_293.png) |
| **菜单语言设置（`Pilot 菜单界面`）** | ![菜单语言-中文](screenshots/zh/11a_menu_ui_293.png) | ![Language-EN](screenshots/en/11a_menu_ui_293.png) |
| **一屏 6 行预拍主菜单（无滚动条）** | ![预拍主菜单-中文](screenshots/zh/12_precap_main_293.png) | ![Pre-Capture Main-EN](screenshots/en/12_precap_main_293.png) |
| **`[?]` 指南：预拍摄（`0x221`）** | ![指南-预拍摄-中文](screenshots/zh/13_guide_221_enable.png) | ![Guide Pre-Capture-EN](screenshots/en/13_guide_221_enable.png) |
| **`[?]` 指南：预拍范围（`0x221`）** | ![指南-预拍范围-中文](screenshots/zh/15_guide_221_range.png) | ![Guide Range-EN](screenshots/en/15_guide_221_range.png) |
| **预拍范围默认入口（`5 张 (推荐)` 在秒数后）** | ![预拍范围默认-中文](screenshots/zh/16_range_2a7_default.png) | ![Range Default-EN](screenshots/en/16_range_2a7_default.png) |
| **预拍范围顶部（`0.1 秒..1.0 秒` 在前）** | ![预拍范围秒数在前-中文](screenshots/zh/18_range_2a7_top_sec.png) | ![Range Time First-EN](screenshots/en/18_range_2a7_top_sec.png) |
| **`[?]` 备选项指南：5 张推荐（`0x222`）** | ![指南-5张-中文](screenshots/zh/17_guide_222_range_5f.png) | ![Guide 5 Frames-EN](screenshots/en/17_guide_222_range_5f.png) |
| **`[?]` 备选项指南：0.5 秒（`0x222`）** | ![指南-0.5s-中文](screenshots/zh/19_guide_222_range_05s.png) | ![Guide 0.5s-EN](screenshots/en/19_guide_222_range_05s.png) |
| **触发方式 3 档选择器（`0x2A7`）** | ![触发方式-中文](screenshots/zh/21_trigger_2a7.png) | ![Start Trigger-EN](screenshots/en/21_trigger_2a7.png) |
| **`[?]` 备选项指南：半按快门（`0x222`）** | ![指南-半按快门-中文](screenshots/zh/22_guide_222_trigger.png) | ![Guide Half-Press-EN](screenshots/en/22_guide_222_trigger.png) |
| **`[?]` 指南：RAW 缓存预留（`0x221`）** | ![指南-RAW缓存预留-中文](screenshots/zh/22a_guide_221_headroom.png) | ![Guide RAW Headroom-EN](screenshots/en/22a_guide_221_headroom.png) |
| **RAW 缓存预留 4 档选择器（`8/6/4/2`）** | ![RAW缓存预留4档-中文](screenshots/zh/22b_headroom_2a7.png) | ![RAW Headroom 4 Choices-EN](screenshots/en/22b_headroom_2a7.png) |
| **`[?]` 备选项指南：激进 2 张风险提示（`0x222`）** | ![指南-激进2张-中文](screenshots/zh/22c_guide_222_headroom_2.png) | ![Guide Max 2 Slots-EN](screenshots/en/22c_guide_222_headroom_2.png) |
| **`[?]` 指南：调试采集（`0x221`）** | ![指南-调试采集-中文](screenshots/zh/22d_guide_221_collect.png) | ![Guide Collect Mode-EN](screenshots/en/22d_guide_221_collect.png) |
| **模块详情与开机加载页（`0x1C3`，`v5.8.2`）** | ![详情页-中文](screenshots/zh/24_detail_1c3.png) | ![Detail 1C3-EN](screenshots/en/24_detail_1c3.png) |
| **退出详情页光标稳停第 6 行（`0x293`）** | ![返回光标-中文](screenshots/zh/25_back_from_1c3_293.png) | ![Return Cursor-EN](screenshots/en/25_back_from_1c3_293.png) |

---

## 六、交付物清单与 SHA-256（v5.8.2）

### 6.1 SD 卡即用安装包（ZIP）

- **当时的预发行版 [`a6700-precap-v5.8.2-menu-i18n-guide.zip`](https://github.com/zhuorantiancheng/a6700-precapture/releases/tag/v5.8.2)**：**`92,561 B`**
  - SHA-256：`9a4168714dbe2126c4f296d53a22cbaa8784ff72aa8dc02eec2f57a6138dfb21`
  - 解压后直接对应 SD 卡根目录 `pilot/`，与仓库目录 [`sd-stage4-package/pilot/`](https://github.com/zhuorantiancheng/a6700-precapture/tree/v5.8.2/sd-stage4-package/pilot/) 字节完全一致。
- *(版本演进注)*：本版本由 `v5.8.0`（精简双语菜单与 `[?]` 指南）→ `v5.8.1`（预拍范围秒数在前/张数在后 + 保留调试采集）→ `v5.8.2`（`RAW 缓存预留` 回归主菜单并新增激进 2 张档）演进而来，对应二进制请以 Release `v5.8.2` 为准。

### 6.2 `v5.8.2` `pilot/` 文件明细

| 文件 | 大小 | SHA-256 |
|---|---|---|
| `pilot/pilot_menu_ui.so` | `147,152 B` | `3f7f7a1ccf023d4ac08e44cf08c213c462b0977f5e461876e71c424380b47a4c` |
| `pilot/pilot_precapture_ctrl.so` | `140,384 B` | `2fe08f0d6677c7fdafe18fe166e5126e298e4d223f75842abb5fd6f8d8392bc2` |
| `pilot/modules.json` | `78 B` | `bade3df78a7ce5956eb92b689f31e8bb6f12d69a0344726d61e750864113c99e` |
| `pilot/modules.example.json` | `78 B` | `bade3df78a7ce5956eb92b689f31e8bb6f12d69a0344726d61e750864113c99e` |
| `pilot/SHA256SUMS.txt` | `261 B` | `3da5a1430169b7c525725e8d7f53f066914b578b3c0bc3aaadf937b692d5dfff` |
| `pilot/README-上机步骤.txt` | `8,482 B` | `69d925866c3471366998572caf054e056529a5882258c0b00747b7a9742721cd` |
| *(内嵌)* `cp_hooks_a6700.bin` | `1,208 B` | `d67cc501c4f2bde09713ede72d1d789b62dcdde71effb1b72aac91d33adfe681` |

---

## 七、主要源码变更索引

- 菜单框架（`menu-ui/`，本轮复用 `v5.8.0`/`v5.8.1` 已冻结二进制）：
  - [`localization.h`](../../menu-ui/localization.h)（中/英双语字符串表与 `auto/en/zh` 模式解析）
  - [`pilot_ui.h`](../../menu-ui/pilot_ui.h)（`PilotMenuLang`、选项/备选项指南结构及 4 个新 API 声明）
  - [`pilot_menu_ui.c`](../../menu-ui/pilot_menu_ui.c)（`0x05EA` 语言槽解码与自动同步、`0x221`/`0x222` 原厂 `[?]` 指南弹窗 Hook、`菜单语言` 配置项）
  - [`build.sh`](../../menu-ui/build.sh)（自动导出符号与 `GLIBC_2.17` 校验）
- 预拍控制器、单测与冒烟脚本（`stage4-precapture/`）：
  - [`pilot_precapture_ctrl.c`](https://github.com/zhuorantiancheng/a6700-precapture/blob/v5.8.2/stage4-precapture/pilot_precapture_ctrl.c)（`v5.8.2-menu-i18n-guide` 5+1 一屏 6 行双语菜单：`RAW Headroom` 重回主菜单并新增第 4 档 `激进 (2 张)`/`Max (2 Slots)`、`headroom_menu_idx_from_cfg` / `headroom_cfg_idx_from_menu` 双向解耦映射、释放 `on_headroom_change` 真机回调并接入双语 Toast 与全量项/档位指南）
  - [`test_host_s4.c`](https://github.com/zhuorantiancheng/a6700-precapture/blob/v5.8.2/stage4-precapture/test_host_s4.c)（更新 T10 校验 2 槽写池与 `headroom_idx=3`、T23 校验 `v5.8.2`、T35 校验 5 项注册与全 4 档 headroom 映射、T36–T37 覆盖全量 EN/ZH 文案、指南、Toast 与 ASCII 日志）
  - [`run_qemu_smoke.sh`](https://github.com/zhuorantiancheng/a6700-precapture/blob/v5.8.2/stage4-precapture/run_qemu_smoke.sh)（更新 `UI_REGISTERED: 5 options` 冒烟校验）
  - [`build.sh`](https://github.com/zhuorantiancheng/a6700-precapture/blob/v5.8.2/stage4-precapture/build.sh)（联合构建双 `.so` 并同步输出至 `sd-stage4-package/pilot/`）

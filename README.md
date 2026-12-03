# Sony ILCE-6700 (Ver.2.00) 预拍摄（Pre-Capture）

> **RAM-only Pre-Capture Pilot module for Sony ILCE-6700 (α6700) Ver.2.00**: built on upstream **[Himpq/Pilot](https://github.com/Himpq/Pilot)** (`ABI v2` + `CP UIPC v4`), featuring zero flash writes, zero AP firmware patches, boot-default OFF, bilingual EN/ZH UI synced to camera language (`0x05EA`), native `[?]` in-camera guides (`0x221`/`0x222`), and a single-screen 6-row menu with 4-tier RAW Headroom (`8/6/4/2` slots).

针对 **Sony ILCE-6700（α6700）Ver.2.00** 的运行期纯内存预拍摄（Pre-Capture）Pilot 模块与增强菜单框架，当前正式预发行版本为 **`v5.8.2-menu-i18n-guide`**。

---

## 一、对 Pilot 上游的依赖（Upstream Pilot Dependencies）

本功能包本身仅包含运行期纯 RAM 模块与文档，**运行与安装强依赖上游开源框架 [Himpq/Pilot](https://github.com/Himpq/Pilot)**（`MIT License`）：

| 依赖组件 | 要求版本 / 来源（上游 `Himpq/Pilot`） | 作用与调用边界 | 缺失或版本不匹配时的表现 |
|---|---|---|---|
| **Pilot AP 底座（必选）** | `Pilot v0.2.x`（推荐 `v0.2.1+` 含 `WBI2` 清理与 `patch.a6700.json`，需 `/usr/lib/pilot.so` 与 `PILOT_ABI_VERSION == 2`） | 提供模块加载及 `PILOT_FEATURE_LOG`、`TIME_UTC`、`APPFW_MEMORY`（本模块**仅只读** `memory_read`，绝不调用 `memory_patch`）、`MODULE_DIR`、`MODULE_FILES`、`CP_MEMORY` | 未装 `pilot.so` 无法加载任何 SD 卡模块；缺少必需特征标志时控制器拒绝运行且 0 写入 |
| **CP UIPC v4 底座（必选）** | 上游 `patch/cp/uipc_v4`（向 `/cp/cpapp-b.bin` 安装 2 处共计 572 B 接收钩子：`0x004A7E52` + `0x00C12D68`） | 接收运行期 `cp_mem->read/write/patch` 请求 | 控制器开机自检 `check_cp_uipc_base()` 自动 **Fail-Closed 锁闭，对 CP 0 写入** |
| **菜单框架 `pilot_menu_ui.so`（推荐成对使用本包增强版，兼容降级上游版）** | 基于上游 `modules/menu_ui`（如 `menu-ui-v0.3.1`，MIT）扩展 | 本包随附增强版新增 4 个可选扩展符号（`pilot_ui_get_language_v1`、`pilot_ui_register_lang_cb_v1`、`pilot_ui_register_option_help_v1`、`pilot_ui_set_module_title_v1`），实现 `0x05EA` 语言同步与 `0x221`/`0x222` `[?]` 指南 | 若使用上游原版 `pilot_menu_ui.so`，控制器仍可通过 `dlsym` 安全加载（10 项基础功能正常），仅自动降级关闭相机语言自动跟随与 `[?]` 指南弹窗 |
| **底座刷写工具与原厂固件（本仓库不提供）** | AP/CP 底座的安装、备份与卸载需通过上游 [Himpq/Pilot](https://github.com/Himpq/Pilot) 完成 | 本仓库**不包含** `appFw.so` / `cpapp-b.bin` 刷写器与任何 Sony 原厂固件 | 仅需向 SD 卡 `/pilot/` 拷贝运行期 `.so`；请先按上游指南装好底座再部署本模块 |

### 刷写 Pilot 基座可能带来的安全隐患

> [!WARNING]
> **请严格区分「刷写 Pilot 持久基座」与「运行本预拍摄模块」两类风险**：本预拍摄模块本身运行期仅写 RAM、0 闪存改动，拔电池即还原；但安装前置 **AP / CP Pilot 基座** 需要向相机持久闪存写入引导补丁，存在以下不可逆或高风险隐患：
>
> - **AP 底座风险（改写 `/usr/lib/appFw.so`、写入 `/usr/lib/pilot.so`、清 `/dev/nflasha5` `WBI2` 休眠快照头）**：写入窗口内若发生物理断电、电池松脱、USB 掉线或文件截断/半写（例如未清 `WBI2` 或原地截断覆盖），可能引发加载器崩溃、无法开机或重启循环；同时属于非官方固件修改，可能影响官方保修，后续升级官方固件前须先用上游工具完整还原原厂基线。
> - **CP UIPC v4 底座高危风险（改写 `/dev/nflasha8` FAT12 分区上的 `/cp/cpapp-b.bin`）**：
>   1. `/cp` 分区**无冗余备份副本**，在写入两个补丁窗口或内核回写 FAT12 根目录时间戳扇区的瞬间发生断电、接触不良或闪存坏块，可能导致 **CP 协处理器无法启动、循环重启甚至永久变砖**；
>   2. **目前尚无已验证的纯软件救砖通道**（公开硬件 Fastboot 方案目前仅验证过只读备份，写回尚未验证），一旦严重损坏可能需送交索尼官方售后维修或更换主板；
>   3. 钩子位于核心 UIPC 消息入口，**首次冷启动即生效且无法离线试跑**；刷前务必核对机型严格为 **ILCE-6700 Ver.2.00**、保存原厂全量镜像备份、电量 > 50% 直连主板 USB，并使用带整包 SHA-256 门禁、只读空洞检查、双阶段 `fsync` 与失败回滚的加固刷写流程；
>   4. **运行期 UIPC v4 通道本身无鉴权**：安装底座后，AP 侧任意能发送 UIPC `0x7E` 消息的 SD 卡模块均可读写 CP 内存（运行期写坏 CP RAM 虽不损闪存、拔电池可恢复，但日常只应加载源码经过审计的可信 `.so` 模块，停用时清空 SD 卡 `modules.json`）。

---

## 二、功能实现清单：已实现 vs 未实现 / 当前限制（Feature Matrix）

### 2.1 已实现功能

| 类别 | 已实现能力 | 验证层级 |
|---|---|---|
| **纯 RAM 可逆预拍核心** | 0 闪存改动、0 AP 代码补丁；开机默认关（0 写入）；9/9 AP + 8/8 CP + 2/2 CP UIPC v4 开机自检 Fail-Closed；5 阶段严格武装与逆序回滚；CP 安全洞 `0x01ABD800` 与开机残留 `G_F0` 自愈；关闭预拍并在管线空闲后自动还原原厂 CP 字节与状态区；SD 卡 `SAFE_STOP` 空文件急停开关 | **`v5.7.3` 真机长稳实测 PASS**（2 次 S1 取消 + 3 批预拍 + 3 次 PLAY + 自动卸载，`vdf=86/86, errs=0`） |
| **拍摄保护与回放兼容** | 仅允许「电子快门」武装，机械快门自动拒装（0 写入）；`1B3D` 禁止态门检；RAW 缓冲池规则 B 动态护池；录像/计时指示灯（VDF Lamp）1:1 精确过滤；回看与连拍自动归组（`CONTINUATION`）正常可用 | **`v5.7.3` 真机实测 PASS** |
| **双端 RAW 池空闲基线校准（`v5.7.4`）** | CP 侧在 `0x01ABD944` 维护 `raw_u_base` 扣减基线，AP 侧独立后台线程监控 `appFw` 写卡缓冲（`0x0998`/`0x0999`）与 CP 管线双端空闲后校准基线，消除跨批拍摄预拍张数衰减 | **离线 88/88 Unicorn + 44/44 CP+`appFw` + 37/37 单测 PASS**，**待实机复测** |
| **一屏 6 行双语菜单、`[?]` 指南与 4 档 RAW 缓存预留（`v5.8.2`）** | `预拍摄`、`预拍范围`（统一 9 档：`0.1..1.0 秒` 在前、`5/10/15 张` 在后，默认 `5 张 (推荐)`）、`触发方式` 3 档、`RAW 缓存预留` 4 档（`保守 8 张` / `安全 6 张(推荐)` / `均衡 4 张` / 新增 `激进 2 张`）、运行期只读 `调试采集 / Collect Mode`、模块详情页（`0x1C3`）；开启期间修改参数支持即时热更新；只读追踪 `0x05EA` 自动匹配简体中文/英文（及手动锁定）；列表页 `0x293` 与选项页 `0x2A7` 原厂 `[?]` 指南弹窗（`0x221`/`0x222`）；兼容旧 schema-4 与 `headroom_idx` `config.json`；严格纯 ASCII 日志 | **37/37 ASan+UBSan 单测 + 真内核 QEMU 冒烟（`boot_writes=0`）+ QEMU 完整 `appFw.so` 双语截屏 EN 24 + ZH 24 帧 PASS**，**待实机复测** |

### 2.2 未实现功能与当前限制

- **仅适配 Sony ILCE-6700（α6700）Ver.2.00**：所有 AP/CP 地址与钩子洞穴均针对 α6700 2.00 固件审计，不支持其他固件版本或 α7C II 等其他机型。
- **仅支持「电子快门 + 连拍」静态拍照**：不支持机械快门、单张拍摄、视频录制模式，以及机身处于禁用电子快门/冲突拍摄模式时（`1B3D` / 快门门检会安全拒装）。
- **受机身原厂缓存容量限制，只能保留有限 RAW 张数（无独立/私有 RAW 暂存扩展）**：受原厂 CP 端 RAW 缓冲池总容量限制，当前**最多仅能保留约 8–9 张压缩 RAW 或约 5–6 张无损压缩 RAW**（即使切至新增 `激进 (2 张)` 档位逼近上限，连续高频猛拍仍可能触发短暂写卡卡顿；默认 `安全 (6 张/推荐)` 档位为了保障全按快门瞬间写卡流畅，预拍可用张数更保守；纯 JPEG 直出不受 RAW 池上限制约）；本模块未实现 AP 私有 RAW 暂存扩展。
- **不包含连拍速度提升（Hi+ 帧率修改）**：保持机身原厂连拍速率上限，不修改传感器的读出/连拍节拍。
- **未实现取景画面（EVF/LCD）实时 HUD 叠加**：取景器/屏幕不显示预拍常驻角标、缓存进度条或倒计时叠加（仅在菜单改值时显示短暂 Toast，需进入菜单查看开关状态）。
- **多语言仅覆盖简体中文与英文**：未实现繁体中文、日文等其他语种翻译（相机语言设为其他语言时自动回退为英文）。
- **不包含底座安装工具与任何原厂固件**：AP/CP 底座需用户通过上游 Pilot 自行安装。
- **实体相机待闭环测试项**：`v5.7.4` 双端空闲基线校准器多批张数一致性、`v5.8.2` `激进 (2 张)` 档位高频连拍与写卡期表现、真机菜单开启 `调试采集` 采样，以及真机系统语言现场热切（中↔英）均待上卡实测确认。

---

## 三、真机菜单双语截屏预览（QEMU 完整 `appFw.so` + `pilot.so`）

| 场景 | 简体中文（相机 `0x19` 自动匹配） | English（相机 `0x00` 自动匹配） |
|---|---|---|
| **一屏 6 行预拍主菜单（`0x293`）** | ![主菜单-中文](docs/v5.8.2-menu-i18n-guide/screenshots/zh/12_precap_main_293.png) | ![Main-EN](docs/v5.8.2-menu-i18n-guide/screenshots/en/12_precap_main_293.png) |
| **`RAW 缓存预留` 4 档（`8/6/4/2`）** | ![RAW缓存预留4档-中文](docs/v5.8.2-menu-i18n-guide/screenshots/zh/22b_headroom_2a7.png) | ![RAW Headroom 4 Choices-EN](docs/v5.8.2-menu-i18n-guide/screenshots/en/22b_headroom_2a7.png) |
| **`激进 (2 张)` `[?]` 指南（`0x222`）** | ![激进2张指南-中文](docs/v5.8.2-menu-i18n-guide/screenshots/zh/22c_guide_222_headroom_2.png) | ![Max 2 Slots Guide-EN](docs/v5.8.2-menu-i18n-guide/screenshots/en/22c_guide_222_headroom_2.png) |

---

## 四、验证总览

| 验证维度 | 范围与结论 | 依据 |
|---|---|---|
| **宿主 ASan + UBSan 单元测试** | **37/37 PASS**（含 2 槽写池、4 档 headroom 映射与旧 `config.json` 兼容、EN/ZH 指南与 ASCII 日志断言） | [`stage4-precapture/test_host_s4.c`](stage4-precapture/test_host_s4.c) |
| **真 α6700 Linux 4.9.337 内核 QEMU 冒烟 & ABI** | **PASS**（`UI_REGISTERED: 5 options + guides`、`boot_writes=0`、`GLIBC_2.17 <= 2.25`、0 TEXTREL） | [`stage4-precapture/run_qemu_smoke.sh`](stage4-precapture/run_qemu_smoke.sh) |
| **QEMU 完整 `appFw.so` + `pilot.so` 双语截屏** | **English 24 帧 + 简体中文 24 帧 PASS**（核心界面逐图核验通过） | [`docs/v5.8.2-menu-i18n-guide/REPORT.md`](docs/v5.8.2-menu-i18n-guide/REPORT.md) |
| **CP 汇编钩子（`cp_hooks_a6700.bin` `1,208 B`）** | 与 `v5.7.4` 逐字节一致（`weight * max(OFF_RAW_HEADROOM, 2)` 原生支持 2 槽；基于 `v5.7.3` 真机 3 批 + 3 次 PLAY `vdf=86/86, errs=0` 基线） | [`docs/field-receipt-v5.7.3/FIELD-RECEIPT.md`](docs/field-receipt-v5.7.3/FIELD-RECEIPT.md) |
| **待实体相机复测项目** | **`v5.8.2` 尚未在实体 α6700 相机上插卡复测连拍拍摄、`激进 (2 张)` 高频写卡表现及 `v5.7.4` 双端空闲校准器**（上卡建议先以默认 `5 张 + 安全 6 张` 试拍确认后再测 `激进 2 张`） | — |

---

## 五、前提条件与 SD 卡快速部署

1. **底座前提**：先按上游 [Himpq/Pilot](https://github.com/Himpq/Pilot) 装好 **Pilot v0.2.x AP 底座** 与 **CP UIPC v4 底座**（缺一不可；缺失时控制器开机自检会自动 Fail-Closed 锁闭且 0 写入）。
2. **获取与成对部署**：
   - 从 [**Release `v5.8.2`**](https://github.com/zhuorantiancheng/a6700-precapture/releases/tag/v5.8.2) 下载 `a6700-precap-v5.8.2-menu-i18n-guide.zip`（或直接使用仓库内 [`sd-stage4-package/pilot/`](sd-stage4-package/pilot/)）；
   - 将 `pilot/` 目录下全部文件（**强烈建议成对更新 `pilot_menu_ui.so` 与 `pilot_precapture_ctrl.so`**，仅留上游旧版 `pilot_menu_ui.so` 将降级丢失语言自动同步与 `[?]` 指南）覆盖到 SD 卡根目录 `/pilot/`；
   - 完整上机检查步骤、安全边界与日志取回说明见：[`sd-stage4-package/README-预拍摄测试步骤与安全说明.md`](sd-stage4-package/README-预拍摄测试步骤与安全说明.md)。

---

## 六、仓库结构与本地构建/测试

```text
.
├── include/                      # Pilot ABI v2 头文件 (pilot.h) 与扩展 UI 接口 (pilot_ui.h)
├── menu-ui/                      # Pilot 菜单框架 (MIT, 基于 Himpq/Pilot：0x05EA 语言同步 + 0x221/0x222 指南)
├── stage4-cp-hooks/              # CP RAM ARMv7 Thumb-2 汇编钩子、LD 脚本与 Unicorn 仿真验证脚本
├── stage4-precapture/            # 预拍摄控制器源码、ASan/UBSan 37 项单测与 QEMU 冒烟脚本
├── sd-stage4-package/            # v5.8.2 SD 卡直用包 (pilot/*.so, modules.json, SHA256SUMS.txt, 使用说明)
├── stage1-probe/                 # 早期阶段 1 只读探针源码（留档）
├── stage2-ctrl/                  # 早期阶段 2 控制原型源码（留档）
├── stage3-precapture/            # 早期阶段 3 原型源码（留档）
├── docs/
│   ├── v5.8.2-menu-i18n-guide/   # v5.8.2 验收报告与 21/22 张中文/英文真机截屏
│   └── field-receipt-v5.7.3/     # v5.7.3 真机多批预拍+回看通关回执与原始日志
├── NOTICE.md                     # 第三方许可、上游 Pilot 依赖详情、署名与无专有固件声明
└── README.md
```

### 运行离线宿主单测（无需专有固件库）

```bash
gcc -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -DSTAGE4_HOST_TEST \
    stage4-precapture/pilot_precapture_ctrl.c stage4-precapture/test_host_s4.c \
    -lpthread -o /tmp/test_host_s4 && /tmp/test_host_s4
```

### 交叉编译 AArch64 `.so` 与可选 CP 验证说明

- **编译目标板 `.so`**：需准备 AArch64 交叉编译器（`aarch64-linux-gnu-gcc`）及与机身一致的 glibc `2.25` 运行时库目录（通过环境变量 `PILOT_A6700_LIB_DIR` 指定），然后运行 `bash stage4-precapture/build.sh`。
- **可选 CP 汇编重编译与 Unicorn 仿真**：`stage4-cp-hooks/build_cp_hooks.sh` 与仿真脚本默认会校验用户自备的原厂参考二进制（本仓库不提供任何专有固件，预构建的 `cp_hooks_a6700.bin` `1,208 B` 已直接内嵌至控制器）。

---

## 七、致谢与声明

详细许可、上游依赖说明与署名见 [`NOTICE.md`](NOTICE.md) 及 [`menu-ui/LICENSE`](menu-ui/LICENSE)：
- 运行底座（AP v0.2.x + CP UIPC v4）与菜单框架基础源自 **[Himpq/Pilot](https://github.com/Himpq/Pilot)**（`MIT License`）；
- 预拍整体架构参考 **`cjryrx/a7c2-precapture`**（`v0.3.0-research`，非商业署名）。

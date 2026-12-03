# Sony ILCE-6700 (Ver.2.00) Stage-4 RAM-Only Pre-Capture (`v5.8.2-menu-i18n-guide`)

> **RAM-only Pre-Capture Pilot module for Sony ILCE-6700 (α6700) Ver.2.00**: zero flash writes, zero AP firmware patches, boot-default OFF, bilingual EN/ZH UI synced to camera language (`0x05EA`), native `[?]` in-camera guides (`0x221`/`0x222`), and a single-screen 6-row menu with 4-tier RAW Headroom (`8/6/4/2` slots).

针对 **Sony ILCE-6700（α6700）Ver.2.00** 的运行期纯内存预拍摄（Pre-Capture）Pilot 模块与辅助菜单框架，当前正式预发行版本为 **`stage4-precap-v5.8.2-menu-i18n-guide`**。

---

## 一、核心特性与安全契约

- **纯 RAM 可逆机制（零闪存改动 / 零 AP 补丁）**：不改动闪存，不调用 `api->memory_patch` 修改 `appFw.so`；所有 CP 钩子仅写入实机审计过的 CP RAM 洞穴（代码洞 `0x00551200` `1,208 B`、状态安全洞 `0x01ABD800` 及 4 × 4B 跳转指令），拔电池冷启动即完全恢复原厂。
- **开机默认关 + Fail-Closed 自检 + 自动卸载**：每次开机默认 `OFF`（开机阶段对 CP 0 写入）；武装前严格校验 AP 9/9、CP 4/4 + 4 钩子点及 CP UIPC v4 底座（`0x004A7E52` / `0x00C12D68`），任一不符即锁闭 0 写入；切回 `关` 且管线空闲后自动还原原厂 CP 字节与状态区，并保留 SD 卡 `SAFE_STOP` 空文件急停开关。
- **双端 RAW 池空闲基线校准（沿用 `v5.7.4`）**：CP 侧在 `0x01ABD944` 维护 `raw_u_base`，AP 侧后台线程监控 `appFw` 写卡缓冲（`0x0998`/`0x0999`）与 CP 管线双端空闲后自动校准基线，消除多批连拍后的预拍张数衰减，同时保留背靠背写卡期规则 B 护池。
- **一屏 6 行双语菜单 + 原厂 `[?]` 指南 + 4 档 RAW 缓存预留（`v5.8.2`）**：
  - 自动只读同步相机系统语言槽 `0x05EA`（`0x19` = 简体中文，其余默认英文），并可在 `Pilot 菜单界面 -> 菜单语言` 手动锁定；
  - 列表页（`0x293`）与备选项页（`0x2A7`）全程支持按机身 `[删除 ?]` 键弹出 Sony 原厂风格指南弹窗（`0x221` / `0x222`），退出后光标稳停原行；
  - 一屏 6 行零滚动：`预拍摄`、`预拍范围`（9 档，`0.1..1.0 秒` 在前、`5/10/15 张` 在后，默认 `5 张 (推荐)`）、`触发方式`、`RAW 缓存预留`（**4 档：`保守 8 张` / `安全 6 张(推荐)` / `均衡 4 张` / 新增 `激进 2 张`**）、`调试采集 / Collect Mode` 与 `模块信息与开关`。

---

## 二、真机菜单双语截屏预览（QEMU 完整 `appFw.so` + `pilot.so`）

| 场景 | 简体中文（相机 `0x19` 自动匹配） | English（相机 `0x00` 自动匹配） |
|---|---|---|
| **一屏 6 行预拍主菜单（`0x293`）** | ![主菜单-中文](docs/v5.8.2-menu-i18n-guide/screenshots/zh/12_precap_main_293.png) | ![Main-EN](docs/v5.8.2-menu-i18n-guide/screenshots/en/12_precap_main_293.png) |
| **`RAW 缓存预留` 4 档（`8/6/4/2`）** | ![RAW缓存预留4档-中文](docs/v5.8.2-menu-i18n-guide/screenshots/zh/22b_headroom_2a7.png) | ![RAW Headroom 4 Choices-EN](docs/v5.8.2-menu-i18n-guide/screenshots/en/22b_headroom_2a7.png) |
| **`激进 (2 张)` `[?]` 指南（`0x222`）** | ![激进2张指南-中文](docs/v5.8.2-menu-i18n-guide/screenshots/zh/22c_guide_222_headroom_2.png) | ![Max 2 Slots Guide-EN](docs/v5.8.2-menu-i18n-guide/screenshots/en/22c_guide_222_headroom_2.png) |

---

## 三、验证状态与实机边界

| 验证维度 | 范围与结论 | 依据 |
|---|---|---|
| **宿主 ASan + UBSan 单元测试** | **37/37 PASS**（含 2 槽写池、4 档 headroom 映射与旧 `config.json` 兼容、EN/ZH 指南与 ASCII 日志断言） | [`stage4-precapture/test_host_s4.c`](stage4-precapture/test_host_s4.c) |
| **真 α6700 Linux 4.9.337 内核 QEMU 冒烟 & ABI** | **PASS**（`UI_REGISTERED: 5 options + guides`、`boot_writes=0`、`GLIBC_2.17 <= 2.25`、0 TEXTREL） | [`stage4-precapture/run_qemu_smoke.sh`](stage4-precapture/run_qemu_smoke.sh) |
| **QEMU 完整 `appFw.so` + `pilot.so` 双语截屏** | **English 24 帧 + 简体中文 24 帧 PASS**（核心界面逐图核验通过） | [`docs/v5.8.2-menu-i18n-guide/REPORT.md`](docs/v5.8.2-menu-i18n-guide/REPORT.md) |
| **CP 汇编钩子（`cp_hooks_a6700.bin` `1,208 B`）** | 与 `v5.7.4` 逐字节一致（`weight * max(OFF_RAW_HEADROOM, 2)` 原生支持 2 槽；基于 `v5.7.3` 真机 3 批 + 3 次 PLAY `vdf=86/86, errs=0` 基线） | [`docs/field-receipt-v5.7.3/FIELD-RECEIPT.md`](docs/field-receipt-v5.7.3/FIELD-RECEIPT.md) |
| **待实体相机复测项目** | **`v5.8.2` 尚未在实体 α6700 相机上插卡复测连拍拍摄、`激进 (2 张)` 高频写卡表现及 `v5.7.4` 双端空闲校准器**（上卡建议先以默认 `5 张 + 安全 6 张` 试拍确认后再测 `激进 2 张`） | — |

---

## 四、前提条件与 SD 卡快速部署

1. **底座前提**：相机需预先安装 **Pilot v0.2.x AP 底座** 与 **CP UIPC v4 加固底座**（缺一不可；缺失时控制器开机自检会自动 Fail-Closed 锁闭且 0 写入）。
2. **获取与成对部署**：
   - 从 [**Release `v5.8.2`**](https://github.com/zhuorantiancheng/a6700-precapture/releases/tag/v5.8.2) 下载 `a6700-precap-v5.8.2-menu-i18n-guide.zip`（或直接使用仓库内 [`sd-stage4-package/pilot/`](sd-stage4-package/pilot/)）；
   - 将 `pilot/` 目录下全部文件（**务必成对更新 `pilot_menu_ui.so` 与 `pilot_precapture_ctrl.so`**）覆盖到 SD 卡根目录 `/pilot/`；
   - 完整上机检查步骤、安全边界与日志取回说明见：[`sd-stage4-package/README-阶段4预拍摄测试步骤与安全说明.md`](sd-stage4-package/README-阶段4预拍摄测试步骤与安全说明.md)。

---

## 五、仓库结构与本地构建/测试

```text
.
├── include/                      # Pilot ABI 与扩展 UI 接口头文件 (pilot.h, pilot_ui.h)
├── menu-ui/                      # Pilot 菜单框架 (MIT, 基于 Himpq/Pilot：0x05EA 语言同步 + 0x221/0x222 指南)
├── stage4-cp-hooks/              # CP RAM ARMv7 Thumb-2 汇编钩子、LD 脚本与 Unicorn 仿真验证脚本
├── stage4-precapture/            # Stage-4 预拍控制器源码、ASan/UBSan 37 项单测与 QEMU 冒烟脚本
├── sd-stage4-package/            # v5.8.2 SD 卡直用包 (pilot/*.so, modules.json, SHA256SUMS.txt, 使用说明)
├── stage1-probe/                 # 早期阶段 1 只读探针源码（留档）
├── stage2-ctrl/                  # 早期阶段 2 控制原型源码（留档）
├── stage3-precapture/            # 早期阶段 3 原型源码（留档）
├── docs/
│   ├── v5.8.2-menu-i18n-guide/   # v5.8.2 验收报告与 21/22 张中文/英文真机截屏
│   └── field-receipt-v5.7.3/     # v5.7.3 真机多批预拍+回看通关回执与原始日志
├── NOTICE.md                     # 第三方许可、设计署名与无专有固件声明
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

## 六、致谢与声明

详细许可与署名见 [`NOTICE.md`](NOTICE.md) 及 [`menu-ui/LICENSE`](menu-ui/LICENSE)：
- 菜单框架源自 **[Himpq/Pilot](https://github.com/Himpq/Pilot)**（`MIT License`）；
- 预拍整体架构参考 **`cjryrx/a7c2-precapture`**（`v0.3.0-research`，非商业署名）。

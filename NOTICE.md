# 第三方许可、上游依赖与署名说明 / Third-Party Notices, Upstream Dependencies & Attribution

## 1. 对 Pilot 上游的运行期与源码依赖 / Upstream Dependencies on Himpq/Pilot

- **运行期框架依赖（[Himpq/Pilot](https://github.com/Himpq/Pilot)，`MIT License`）**
  - **AP 底座（Pilot `v0.2.x` / 推荐 `v0.2.1+`，`PILOT_ABI_VERSION = 2u`）**：需预装 `/usr/lib/pilot.so` 与 `patch.a6700.json` 对应开机钩子；控制器使用其 `PILOT_FEATURE_LOG`、`PILOT_FEATURE_TIME_UTC`、`PILOT_FEATURE_APPFW_MEMORY`（仅只读 `memory_read`，绝不调用 `memory_patch`）、`PILOT_FEATURE_MODULE_DIR`、`PILOT_FEATURE_MODULE_FILES` 与 **`PILOT_FEATURE_CP_MEMORY`**（`cp_mem->read/write/patch`）。
  - **CP UIPC v4 底座（上游 `patch/cp/uipc_v4`）**：需预装 `/cp/cpapp-b.bin` 两处 UIPC v4 接收钩子（`0x004A7E52` + `0x00C12D68`）；缺失时本模块开机自检自动 Fail-Closed 锁闭、对 CP **0 写入**。
  - **菜单框架扩展（`menu-ui/`、`include/pilot.h`）**：基于 **[Himpq/Pilot](https://github.com/Himpq/Pilot)**（`MIT License`，完整原文保留于 [`menu-ui/LICENSE`](menu-ui/LICENSE)）的 `modules/menu_ui` 与 `patch/pilot.h`（ABI v2）适配并扩展，新增 `pilot_ui_get_language_v1`、`pilot_ui_register_lang_cb_v1`、`pilot_ui_register_option_help_v1`、`pilot_ui_set_module_title_v1` 四个可选符号；控制器通过 `dlsym` 可选探测，即使搭配上游原版 `pilot_menu_ui.so` 也可安全加载并自动降级（关闭语言自动同步与 `[?]` 指南弹窗）。

## 2. 预拍摄架构参考署名 / Architecture Reference Attribution

- **预拍摄架构设计参考**：**`cjryrx/a7c2-precapture`（`v0.3.0-research`，非商业署名）**。本仓库围绕 Sony ILCE-6700（Ver.2.00）重新独立分析、验证了 AP/CP 内存偏移、状态洞穴与保护策略。

## 3. 商标与非关联声明 / Trademarks & Disclaimer

- Sony、α / Alpha、ILCE-6700 等名称与标识均为索尼集团公司（Sony Group Corporation）及其关联方商标。
- 本项目为独立技术研究与开源实验模块，与 Sony 官方无任何关联、赞助或背书关系。
- 使用本模块仅限个人学习与科研自测，所有风险由使用者自行承担（详见各阶段文档中的安全说明与急停机制）。
- **Pilot 基座刷写安全提示**：本预拍摄模块本身仅操作运行期 RAM，但前置 AP 底座（改写 `/usr/lib/appFw.so`、`/usr/lib/pilot.so` 与清理 `/dev/nflasha5` `WBI2` 快照头）与 CP UIPC v4 底座（改写无冗余备份的 `/dev/nflasha8` `/cp/cpapp-b.bin`）涉及持久闪存写入；写入期断电或校验失效存在导致无法开机、CP 启动异常甚至变砖（目前无已验证纯软件救砖通道）及影响官方保修/升级的风险，且装好底座后 UIPC v4 通道本身无鉴权，请仅加载经过审计的可信 `.so` 模块。

## 4. 无专有固件与无刷写器策略 / Zero Proprietary Firmware & Installer Policy

- 本仓库**不包含、也不分发**任何 Sony 原厂固件镜像、`appFw.so`、`cpapp-b` 分区二进制或其他受版权保护的原厂闭源二进制文件。
- 本仓库**不包含** AP/CP 固件底座刷写工具（`pilot_ap_flash` / `cp_flash`）；底座安装与恢复请使用上游 **[Himpq/Pilot](https://github.com/Himpq/Pilot)**。
- `stage4-cp-hooks/` 中涉及原厂字节比对或 Unicorn 仿真的脚本默认要求用户自行准备合法来源的本地参考二进制，不会从本仓库下载或托管。

# Sony ILCE-6700（Ver.2.00）阶段 4 预拍摄测试步骤与安全说明

> **现行包版本**：`stage4-precap-v5.8.2-menu-i18n-guide`（2026-12-03）  
> **验证状态**：  
> - **菜单 UI / 双语自动跟随 / `[?]` 指南弹窗 / RAW 缓存预留 4 档（含激进 2 张）/ 调试采集入口**：已在 QEMU 完整 α6700 固件（真 `appFw.so` + `pilot.so`）下完成简体中文（`0x19`）与英文（`0x00`）各 24 帧全链路截屏真图核验，宿主 ASan+UBSan **37/37 PASS**，真内核 QEMU 冒烟 **PASS（0 写入）**。  
> - **底层 CP 预拍钩子与实机状态**：内嵌 CP 钩子 `cp_hooks_a6700.bin`（`1,208 B`）与 `v5.7.4` **逐字节一致**（汇编 `headroom_u = weight * max(OFF_RAW_HEADROOM, 2)` 原生支持 2 张档位，88/88 Unicorn + 44/44 CP+`appFw` PASS，基于 `v5.7.3` 真机多批长稳 0 冻机基线）；**本版 `v5.8.2` 尚未在实体相机插卡复测连拍拍摄与激进 2 张实拍**。  
> **相关报告与归档**：[`v5.8.2` 菜单优化验收报告](../docs/v5.8.2-menu-i18n-guide/REPORT.md) · [`v5.8.2` Release 归档](https://github.com/zhuorantiancheng/a6700-precapture/releases/tag/v5.8.2) · [`v5.7.3` 实机回执](../docs/field-receipt-v5.7.3/FIELD-RECEIPT.md)

---

## 一、包内交付文件与 SHA-256（`./pilot/`）

> **重要**：`v5.8.2` 需同时使用新版 `pilot_menu_ui.so` 与 `pilot_precapture_ctrl.so`，部署时**务必成对覆盖**到 SD 卡 `/pilot/` 目录。

详细随包文本说明见 [`pilot/README-上机步骤.txt`](./pilot/README-上机步骤.txt)，完整校验值见 [`pilot/SHA256SUMS.txt`](./pilot/SHA256SUMS.txt)：

| 文件 | 大小 | SHA-256 | 说明 |
|---|---|---|---|
| `pilot_menu_ui.so` | `147,152 B` | `3f7f7a1ccf023d4ac08e44cf08c213c462b0977f5e461876e71c424380b47a4c` | Pilot 菜单框架升级版：原生相机语言 `0x05EA` 自动匹配、原厂 `[?]` 指南弹窗 `0x221`/`0x222`、双语实时回调与中/英/跟随配置 |
| `pilot_precapture_ctrl.so` | `140,384 B` | `2fe08f0d6677c7fdafe18fe166e5126e298e4d223f75842abb5fd6f8d8392bc2` | `v5.8.2` 预拍摄控制器：一屏 6 行双语菜单（含秒数在前/张数在后预拍范围、`RAW 缓存预留` 4 档（`8/6/4/2` 张）与单独保留的调试采集开关）+ 全项/备选项指南 + 后台只读采样线程，内嵌 `cp_hooks_a6700.bin`（`1,208 B` `d67cc501...`）与空闲校准器 |
| `modules.json` / `modules.example.json` | `78 B` | `bade3df78a7ce5956eb92b689f31e8bb6f12d69a0344726d61e750864113c99e` | Pilot 模块加载清单（先 `pilot_menu_ui.so`，后 `pilot_precapture_ctrl.so`） |

---

## 二、一屏 6 行菜单结构与交互说明

原 9 项偏研发菜单经 `v5.8.0`/`v5.8.1` 精简后，于 `v5.8.2` 将日常可调的 **`RAW 缓存预留 / RAW Headroom`**（新增 `激进 (2 张)` 档位）放回主菜单，形成 **一屏 6 行**（无翻页滚动），并全程接入 Sony 原厂 `[删除 ?]` 机身内指南弹窗：

| 菜单项（简体中文 / English） | 备选项 | 作用说明 |
|---|---|---|
| **预拍摄** / `Pre-Capture` | `关` / `开`（`Off` / `On`） | 开启或关闭预拍摄。仅支持「电子快门 + 连拍」；开机默认关，关闭且空闲后自动卸载恢复原厂状态。 |
| **预拍范围** / `Pre-Shoot Range` | `0.1 秒` .. `1.0 秒` / `5 张 (推荐)` / `10 张` / `15 张` | 将原 `Limit Mode` 与 `Pre-Shoot Time` 合并为统一 9 档，**秒数在前、张数在后**；默认选中 `5 张 (推荐)`，开启期间更改即时生效。 |
| **触发方式** / `Start Trigger` | `半按快门` / `AF-ON 键` / `半按 / AF-ON` | 选择按住哪个按键开始预缓存，全按快门保存。 |
| **RAW 缓存预留** / `RAW Headroom` | `保守 (8 张)` / `安全 (6 张/推荐)` / `均衡 (4 张)` / `激进 (2 张)` | 为全按快门瞬间留出额外 RAW 缓存槽，从上到下按预留量单调递减；默认 **`安全 (6 张/推荐)`**，新增 **`激进 (2 张)`** 约可容纳 8–9 张 RAW 预拍（适配 0.8s），连续猛拍有写卡卡顿风险；仅影响 RAW，纯 JPEG 不受限。 |
| **调试采集** / `Collect Mode` | `关` / `开`（`Off` / `On`） | **运行期只读调试开关**（开机自动重置为关）：持续采集 CP 管线、RAW 池（含 `rbase`/`wbuf`）与回放门控状态写入存储卡 `precap_trace.txt`，不修改相机内存，测试完建议关闭以落盘汇总。 |
| **模块信息与开关** / `Module Info & Switch` | 进入详情页（`0x1C3`） | 查看版本、模块总览与路径，并控制相机开机是否自动加载本模块。 |

- **`RAW 缓存预留` 4 档映射与旧配置兼容**：
  - 菜单从上到下展示 `保守 (8 张)`（`headroom_idx=2`）→ `安全 (6 张/推荐)`（`headroom_idx=0`，默认）→ `均衡 (4 张)`（`headroom_idx=1`）→ `激进 (2 张)`（`headroom_idx=3`）；底层 `cp_hooks_a6700.bin` 原生计算 `weight * max(OFF_RAW_HEADROOM, 2)`，无需改汇编即可直接生效；旧 `config.json` 中 `0/1/2` 配置升级后含义保持完全不变。
- **查看详细指南**：在 Pilot 根菜单、预拍摄主菜单或备选项选择器中，高亮任意行并按机身 **`[垃圾桶 ?]`（删除键）**，即可打开原生黑底橙标指南页，按中键（确定）关闭返回且光标稳停原行。
- **自动跟随相机语言**：默认 `菜单语言 = 跟随相机 / Auto (Camera)`，自动只读跟随 `appFw.so` 系统语言（`0x05EA`：`0x19` = 简体中文，其余默认英文），切换系统语言无需重启即生效；也可在 `Pilot -> Pilot 菜单界面 -> 菜单语言` 中手动锁定为 `English` 或 `简体中文`。
- **底层排障开关收拢**：`Unhook CP RAM`、`Report PLAY Block`、`Reboot Recovery` 仍移出日常菜单，由关闭预拍摄后的管线空闲自动卸载与 `SAFE_STOP` 机制承接，降低误触风险。

---

## 三、前提条件与安全契约

1. **底座前提（缺一不可）**：
   - **AP 底座**：Pilot v0.2.x（`/usr/lib/appFw.so` + `/usr/lib/pilot.so`）；
   - **CP 底座**：CP UIPC v4 加固底座（`0x004A7E52` + `0x00C12D68`）。底座不匹配时开机自检自动 Fail-Closed 锁闭，**0 字节写入 CP**。
2. **零闪存改动 / 零 AP 代码补丁**：控制器保持对 `appFw.so` 严格 0 写入（仅只读语言槽 `0x05EA` 与状态属性）；所有 CP 钩子仅写入实机验证过的 CP RAM（`0x00551200` `1,208 B` + 安全洞 `0x01ABD800` + 4 × 4B 跳转字节），拔电池冷启动即完全恢复原厂。
3. **开机默认 OFF + BK4 残留自愈**：仅手动切换 `预拍摄 = 开` 并通过电子快门（`0x04BD=1`）与基线门检后才部署；任一步骤失败自动逆序回滚；开机检测到残留 `boot_G != 0` 且 `hooks=0` 时自动清零自愈（`CP_BOOT_G_SELFHEAL`）。
4. **双端 RAW 池空闲基线校准（沿用 v5.7.4）**：在 `0x01ABD944` 维护 `raw_u_base`，武装态下由 AP 独立后台线程在 AP 写卡缓冲（`0x0998`/`0x0999`）与 CP 管线均空闲稳定 `1.0 s`（回退 `2.5 s`）后自动校准，消除多批拍摄张数衰减，同时保留背靠背写卡期规则 B 实时护池。
5. **急停开关与纯 ASCII 日志**：
   - 将空文件 `SAFE_STOP` 放入 SD 卡 `/pilot/modules/pilot_precapture_ctrl/` 下，下次开机即零写入休眠；
   - `stage4_log.txt` 与 `precap_trace.txt` 严格保持纯英文 ASCII，方便脚本与排错解析。

---

## 四、部署与实机验收步骤

1. **成对拷贝到卡**：备份 SD 卡原有 `/pilot/` 后，将 [`./pilot/`](./pilot/) 下全部文件（特别是 `pilot_menu_ui.so` 和 `pilot_precapture_ctrl.so`）覆盖到 SD 卡根目录 `/pilot/`。
2. **冷启动核对双语菜单与指南**：
   - 装回电池开机，进入 `设置 → 操作自定义 → Pilot`（英文系统：`Setup → Operation Customize → Pilot`）；
   - 确认 Pilot 菜单与相机系统语言自动匹配；
   - 进入「预拍摄」确认一屏 6 行布局（含 `RAW 缓存预留` 与 `调试采集`）；逐行按机身 `[删除 ?]` 确认指南弹窗显示清晰且返回后光标不漂移；进入「RAW 缓存预留」确认 `保守 (8 张)` → `安全 (6 张/推荐)` → `均衡 (4 张)` → `激进 (2 张)` 顺序及各自 `[删除 ?]` 指南风险提示。
   - 可在相机系统设置里切换「简体中文 ↔ English」，无需重启再进 Pilot 菜单验证即时同步。
3. **实拍与激进 2 张档试拍验证**：
   - 确认机身已设「电子快门 + 连拍 Hi+」；建议先以默认 `5 张 (推荐)` + `安全 (6 张/推荐)` 试拍一批确认稳定；
   - 如需追求更大 RAW 预拍容量（如 `0.8 秒` 或 `10 张` 窗口），可将 `RAW 缓存预留` 调至 `均衡 (4 张)` 或 `激进 (2 张)`，必要时先开启 `调试采集 = 开` 再开 `预拍摄 = 开`，观察连拍与写卡期是否顺畅及 `precap_trace.txt` 计数；
   - 测试完毕先切回 `预拍摄 = 关` 等待管线空闲自动恢复原厂状态，再切回 `调试采集 = 关` 落盘 `[COLLECT_DONE]` 汇总。
4. **日志取回**：将 SD 卡 `/pilot/log.txt`、`/pilot/modules/pilot_precapture_ctrl/stage4_log.txt`、`/pilot/modules/pilot_precapture_ctrl/precap_trace.txt` 与 `/pilot/module.log` 拷回核验。

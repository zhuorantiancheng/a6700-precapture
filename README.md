# α6700 预拍摄 / Pre-Capture for α6700

适用于 **Sony ILCE-6700（α6700）Ver.2.00** 的 Pilot 预拍摄模块。当前版本为 **v5.9.0**。相机在半按快门或按住 AF-ON 时缓存画面，全按快门后将保留的画面与随后的连拍一起写入存储卡。

A **v5.9.0** Pilot module for the **Sony ILCE-6700 (α6700), firmware Ver.2.00**. Hold the selected trigger to buffer frames, then press the shutter fully to save those frames along with the ensuing burst.

[中英安装包和校验文件 / Download and checksums](https://github.com/zhuorantiancheng/a6700-precapture/releases/tag/v5.9.0) · [中文图文说明书](docs/manual/zh-CN.md) · [Illustrated English manual](docs/manual/en.md)

## 兼容性与 Pilot 依赖 / Compatibility and Pilot dependency

- 相机需要预先安装 [Himpq/Pilot](https://github.com/Himpq/Pilot) 的 **AP 运行环境（ABI v2）和 CP UIPC v4 底座**。预拍支持电子快门 **Hi、Hi+**。Mid、Lo 使用原厂连拍。其他机型或固件版本未经验证。
- Requires the **Pilot AP runtime (ABI v2) and CP UIPC v4** on the camera. Pre-capture supports electronic-shutter **Hi and Hi+**. Mid and Lo use normal continuous shooting. Other bodies and firmware versions are unverified.
- **存储卡建议 / Recommended SD card**\
  推荐使用 **UHS-II V90 SD 卡**，尤其是在 Hi 或 Hi+ 档连续多轮预拍 RAW 时，以提高持续写入速度、缩短等待缓存写入的时间。V90 表示在标准测试条件下最低顺序写入速度为 **90 MB/s**。\
  Use a **UHS-II V90 SD card** for higher sustained write speeds and faster buffer clearing, especially when shooting repeated RAW bursts with Hi or Hi+ pre-capture. V90 specifies a minimum sequential write speed of **90 MB/s** under standard test conditions. [Sony Help Guide](https://helpguide.sony.net/ilc/2320/v1/en/contents/0002H_usable_memory_card.html) · [SD Association Speed Class](https://www.sdcard.org/developers/sd-standard-overview/speed-class/)

**Pilot 刷写风险与责任**\
刷写 Pilot 底座会写入相机闪存。固件或补丁不匹配、写入中断或校验失败可能导致启动失败、设备变砖、数据丢失，并可能影响原厂保修或升级。请先备份数据，并按照 Pilot 上游文档操作。在适用法律允许的范围内，本项目及维护者不对安装、刷写、升级或恢复 Pilot 底座过程中产生的设备损坏、数据丢失或其他损失承担责任。

**Pilot flashing risks and liability**\
Installing the Pilot base writes to camera flash. An incompatible image or patch, an interrupted write, or failed verification can cause boot failure, brick the camera, cause data loss, or affect warranty or firmware updates. Back up your data and follow the upstream Pilot documentation. To the extent permitted by applicable law, this project and its maintainers are not liable for device damage, data loss, or other losses incurred while installing, flashing, updating, or recovering the Pilot base.

## 安装与使用 / Install and use

1. 关闭相机并备份 SD 卡上的 `pilot/`。下载中英安装包并核对 SHA-256。将两个配套的 `.so` 一起复制到卡上 `pilot/`。已有 `modules.json` 时合并模块条目，菜单模块排在控制器前面。\
   Power off the camera, back up `pilot/` on the SD card, and verify the download. Copy both supplied `.so` files into `pilot/`. If `modules.json` already exists, merge the entries with the menu module listed first.
2. 在照片模式选电子快门和连拍。打开 **设置 → 操作自定义 → Pilot → 预拍摄**，启用后等待取景图标出现。首次试拍可用 **5 张、半按快门、安全（6 张/推荐）**。\
   In photo mode, select the electronic shutter and a continuous drive mode. Open **Setup → Operation Customize → Pilot → Pre-Capture**, enable it, and wait for the viewfinder icon. Try **5 Frames**, **Half-Press (S1)**, and **Safe (6, Rec.)** first.
3. 通过原厂自定义键或 Fn 菜单选择 **启用/停用预拍摄**，可绑定一个照片 C 键和多个照片 Fn 格。用原厂 **拍摄设置存储** 将当前开关保存到机身 **1、2、3**。\
   Assign **Toggle Pre-Capture** in the native menus to one photo custom button and one or more photo Fn slots. Use **Camera Set. Memory** to register the current state to body slots **1, 2, or 3**.

支持按时间或按张数预拍（5、10 张），支持半按、AF-ON 或任一键触发。机身 1–3 各自记录预拍开关，普通照片档共用一份开关记录，两类记录均随本模块的 SD 配置保存。开机自动恢复预拍时，首次启用会等待取景图标和快门松开，加载期间半按照常对焦。

Choose a time window or a 5- or 10-frame limit, and use the half-press, AF-ON, or either as the trigger. Body slots 1–3 have individual pre-capture states. Regular photo modes share a separate state. Both are stored in the module’s SD card configuration. On startup, automatic activation waits for the viewfinder icon and shutter release so the first half-press can focus normally while the module loads.

## 错误反馈 / Bug reports

在相机上打开 **预拍摄 → 调试采集**，复现后关闭采集并保存日志。在表单中填写版本、拍摄设置和复现步骤，并上传脱敏后的日志。 [提交错误反馈](https://github.com/zhuorantiancheng/a6700-precapture/issues/new?template=precapture-bug.yml) · [采集与上传步骤](docs/manual/zh-CN.md#7-采集日志并提交错误反馈)

Enable **Pre-Capture → Trace**, reproduce the issue, then turn Trace off to save. Use the form to describe the issue and attach the redacted logs. [Report a bug](https://github.com/zhuorantiancheng/a6700-precapture/issues/new?template=precapture-bug.yml) · [Capture and upload instructions](docs/manual/en.md#7-capture-logs-and-report-a-bug)

## 源码与验证 / Source and verification

| 目录 / Directory | 用途 / Purpose |
| --- | --- |
| [`controller/`](controller/) | 预拍控制、配置和宿主回归 / Pre-capture, settings, and host regression tests |
| [`menu-ui/`](menu-ui/) | 相机内菜单与快捷键 / In-camera menus and shortcuts |
| [`capture-hooks/`](capture-hooks/) | 拍摄协处理器的运行期钩子 / Runtime capture-processor hooks |
| [`sd-package/`](sd-package/) | SD 卡载荷示例 / SD card payload |
| [`docs/`](docs/) · [`archive/`](archive/) | 说明、验证记录和早期原型 / Manuals, validation, and early prototypes |

在 Linux 或 WSL 中准备 GCC、AArch64 GNU 交叉编译工具和从合法来源取得的目标 glibc 2.25 库。令 `PILOT_A6700_LIB_DIR` 指向相机目标库目录，执行 `bash controller/build.sh`。两个模块生成到 `sd-package/pilot/`。\
On Linux or WSL, install GCC and the AArch64 GNU cross-toolchain, obtain the target glibc 2.25 libraries, set `PILOT_A6700_LIB_DIR` to their directory, and run `bash controller/build.sh`. The two modules are built into `sd-package/pilot/`.

v5.9.0 已通过宿主、原厂 CP 指令回放和包内控制器 ARM QEMU 验证。时间档位受当前缓冲容量限制，使用无损 RAW 时隐藏 2 槽选项。最终发布包的机身拍摄仍待复测。\
v5.9.0 passed host, native CP instruction replay, and ARM QEMU controller checks. Available time presets follow the current buffer capacity. Lossless RAW omits the 2-slot reserve. Physical-camera shooting with the final package remains to be tested. [v5.9.0 验证 / Validation](docs/v5.9.0/REPORT.md)

[上游许可、署名与声明 / Upstream licenses, attribution, and disclaimer](NOTICE.md)

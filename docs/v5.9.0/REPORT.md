# v5.9.0 验证 / Validation

## 机身日志 / Camera observations

v5.8.43 在 α6700 Ver.2.00 记录到 Hi、Hi+ 的半按缓存、松手排空和进入回放。无损 RAW 的缓存预算随后从 0.8 秒回退到 0.5 秒，张数上限为 4。本轮日志没有全按存片记录。v5.9.0 的最终载荷仍待机身复测。

On α6700 Ver.2.00, v5.8.43 logged half-press buffering in Hi and Hi+, release and drain, then entry into playback. The lossless RAW budget fell back from 0.8 seconds to 0.5 seconds with a four-frame cap. This recording contains no full-press save. Physical-camera testing of the final v5.9.0 binaries is pending.

## 修订与离线验证 / Changes and offline verification

- 更改画质或预留量时，菜单和存档采用最终应用的设置。当前页同步刷新预拍范围和预留量。 / The menu and saved settings follow the final applied camera format and reserve. The current page refreshes both dependent rows.
- 相机仍在处理半按时延后预拍设置更新。已启用时，如果写入回执丢失，先尝试回读。无法确认时保留触发及已有钩子，并锁定后续写入。 / Live updates wait while a half-press is active. If the write reply is lost while pre-capture is armed, the controller attempts readback. An unverified result leaves the trigger and hooks in place and locks subsequent writes.
- 宿主 ASan/UBSan 回归覆盖格式变更、快门延后、写入回执异常和菜单联动。原厂 CP 指令回放覆盖 105 项流水线检查、44 项拍摄与回放检查、缓存及八项低速切档。最终控制器通过 Sony ARM 内核 QEMU 的冷启动恢复、采集启停和 Mid、Lo 拒绝开启用例。 / Host ASan/UBSan checks cover format changes, shutter deferral, reply loss, and linked menu values. Native CP instruction replay covers 105 pipeline checks, 44 capture and playback checks, buffer limits, and eight low-speed transitions. The final controller passed cold recall, trace start/stop, and Mid/Lo refusal in QEMU with the Sony ARM kernel.

重新生成 CP 载荷时，可令 `PILOT_A6700_CP_IMAGE` 指向自备的 Ver.2.00 stock CP 镜像，再运行 `bash capture-hooks/build_cp_hooks.sh`。\
To regenerate the CP payload, set `PILOT_A6700_CP_IMAGE` to your own stock Ver.2.00 CP image and run `bash capture-hooks/build_cp_hooks.sh`.

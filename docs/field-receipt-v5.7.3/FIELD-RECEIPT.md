# α6700 `v5.7.3-safecave-heal` 真机多批＋三轮回看实测回执（卡死根治 PASS + 跨批 `pool.u` 漂移实证）

> **测试日期**：2026-12-02  
> **适用机型与固件**：SONY ILCE-6700（`α6700`）Ver.2.00  
> **被测包版本**：`stage4-precap-v5.7.3-safecave-heal`（历史实测版本 v5.7.3，现行交付见 `sd-stage4-package/pilot/` v5.8.2）  
> **实机日志原件**：[`stage4_log.txt`](./stage4_log.txt)（`3,106 B`，28 行）· [`precap_trace.txt`](./precap_trace.txt)（`52,956 B`，385 行）· [`module.log`](./module.log)（`10,712 B`，85 行，末尾第 59–85 行为本轮完整记录）· [`SHA256SUMS.txt`](./SHA256SUMS.txt)

---

## 一、核心结论

1. **PLAY 回看后卡死问题已彻底根治（PASS）**：
   - 将 CP 状态洞穴从原厂活跃对象 `VDF::SubsystemDataDevEvf`（`0x01209000`）迁移至审计死区 `0x01ABD800` 后，本轮在保持预拍武装状态下连续完成 **2 次 S1 取消 + 3 批完整 S1→S2 预拍（`gid=121 / 122 / 123`）+ 3 次完整 PLAY 回看退出后再半按拍摄 + 菜单关闭安全卸载（`CP_UNHOOK_OK`）**，全程无一次状态区被清零、无一次卡死。
   - 总计处理 `86` 帧 Timeshift 预拍帧：**`vdf=86/86`**、**`lamp_filtered_cnt=86`**（精确 1:1 匹配）、**`ovw=0`**、**`tok=0`**、**`errs=0`**，3 批照片均可正常回看且自动归组（`gtype=1 CONTINUATION`）。
2. **新发现并 100% 定位“第 1 批张数多于后续各批”的根因**：
   - 依托 `v5.7.3` 新增的 `pool=(a,f,u,lim,ref)` 全量遥测，日志直接证明：CP `[0x0198AE7C+0x1C]`（`pool.alloc`）对每帧 RAW 都 `+weight`，而 `[0x0198AE7C+0x20]`（`pool.free`）**仅在 CP 端丢弃帧时递增**（Stage 6 seq 8 → `0x0046C638(2, fmt)`）；**所有落盘保存的帧**将 RAW 缓冲所有权移交 AP 写卡后由 AP 自行回收，不会回写 CP 的 `pool.free`。
   - 因此每保存 `N` 帧 weight-2 RAW，`u = pool.alloc - pool.free` 就永久抬高 `2N`（本轮实测 `0 → 16 → 24 → 36`），而 `lim=24` 恒定不变；从第 2 批起 `cp_raw_pressure_hook` 规则 B 在每一帧都被虚假触发，将预拍队列 `q` 锁死在保底值 `min_keep = 2`（而非第 1 批的 `q = 5`），直接导致后续各批成片张数比第 1 批少 `3` 张预拍帧。

---

## 二、实机完整时间线（`precap_trace.txt` + `stage4_log.txt`）

| 阶段 | 时间区间（`mono_ms`） | 日志依据 | 关键状态与结果 |
|---|---|---|---|
| 自检与武装 | `16348..22354` | [`stage4_log.txt#L4-L13`](./stage4_log.txt#L4-L13) · [`precap_trace.txt#L14-L18`](./precap_trace.txt#L14-L18) | `AP=10/10 CP=8/8 caves=OK hooks=0x0 boot_G=00000000`；武装 `Time(0.5s) / headroom=6`，`G: 00000000 -> 10110132`，`cp_state=stage4`，`pool=(a=0,f=0,u=0,lim=24,ref=0)` |
| S1 取消 × 2 | `23296..26048`、`34240..34533` | [`precap_trace.txt#L19-L108`](./precap_trace.txt#L19-L108) | 分别预拍 `21` 帧与 `2` 帧后松开 S1 未按 S2；全部帧由 CP 丢弃，`pool=(a=42,f=42,u=0)` → `(a=46,f=46,u=0)`，**`u` 精确归零** |
| **第 1 批（`gid=121`）** | `34757..36558` | [`precap_trace.txt#L110-L181`](./precap_trace.txt#L110-L181) | 起拍 `u=0`；S1 期间 `q` 稳定在 **`5`**（`u=12`, `lim-u=12 >= headroom_u=12`）；S2 连拍保存 **8 张**（`5` 预拍 + `3` S2），结束 `pool=(a=86,f=70,u=16,lim=24,ref=0)`、`inf=8`、`vdf=43/43` |
| **PLAY 回看 1** | `45794..49193` | [`precap_trace.txt#L184-L205`](./precap_trace.txt#L184-L205) | `mode 2->4` 回看 `gid=121`，半按退回 `mode 4->2`；`0x01ABD800` 状态区全程维持 `cp_state=stage4` |
| **第 2 批（`gid=122`）** | `51533..53739` | [`precap_trace.txt#L206-L266`](./precap_trace.txt#L206-L266) | 起拍即带 **`u=16`**；第 2 帧入队后 `u=22`（`24-22=2 < 12`）持续触发规则 B，`prn: 25->44` 将 `q` 锁死在 **`2`**；S2 保存 **4 张**（`2` 预拍 + `2` S2），结束 `pool=(a=132,f=108,u=24,lim=24,ref=0)`、`inf=4`、`vdf=66/66` |
| **PLAY 回看 2** | `56154..58307` | [`precap_trace.txt#L267-L286`](./precap_trace.txt#L267-L286) | `mode 2->4` 回看 `gid=122`，半按退回 `mode 4->2`；`cp_state=stage4` 纹丝不动（`v5.7.2` 正是在此处退出后 `118 ms` 被清零导致卡死） |
| **第 3 批（`gid=123`）** | `58663..61247` | [`precap_trace.txt#L287-L347`](./precap_trace.txt#L287-L347) | 起拍即 **`u=24 == lim`**；首帧起 `u=28..32 > lim=24` 帧帧触发规则 B，`prn: 44->56` 再次锁死 **`q=2`**；S2 保存 **6 张**（`2` 预拍 + `4` S2），结束 `pool=(a=172,f=136,u=36,lim=24,ref=0)`、`inf=6`、`vdf=86/86` |
| **PLAY 回看 3** | `61976..72588` | [`precap_trace.txt#L352-L376`](./precap_trace.txt#L352-L376) | `mode 2->4` 回看 `gid=123`，半按退回 `mode 4->2`；一切正常 |
| 菜单关闭与安全卸载 | `83770`（`00:01:23Z`） | [`stage4_log.txt#L15-L28`](./stage4_log.txt#L15-L28) · [`precap_trace.txt#L378-L385`](./precap_trace.txt#L378-L385) | `PRECAP_DISARMED` → `LAMP_FILTER_STATS: lamp_filtered_cnt=86` → `CP_UNHOOK_OK`（4 钩子恢复原厂、代码与状态洞穴清零）→ `COLLECT_DONE status=OK samples=576 events=58 errs=0` |

---

## 三、跨批 `pool.u` 漂移定量对照表

| 批次 | 起拍 `pool=(a,f,u)` | 结束 `pool=(a,f,u)` | 净增 `Δu` | 本批保存张数（`cp_inf`） | `Δu / 张数` | S1 队列上限 `q` | 备注 |
|---|---:|---:|---:|---:|---:|---:|---|
| S1 取消 1+2 | `(0, 0, 0)` | `(46, 46, 0)` | `0` | `0` | — | `5` | 23 帧全由 CP 丢弃，`f` 100% 追平 `a` |
| **Batch 1** | `(46, 46, 0)` | `(86, 70, 16)` | `+16` | **8**（`5` 预拍 + `3` S2） | **`2.0`** | **`5`** | 仅正常按 `headroom=6` 稳态轮转 |
| **Batch 2** | `(86, 70, 16)` | `(132, 108, 24)` | `+8` | **4**（`2` 预拍 + `2` S2） | **`2.0`** | **`2`** | 规则 B 在 `u=22` 时帧帧强剪至 `min_keep=2` |
| **Batch 3** | `(132, 108, 24)` | `(172, 136, 36)` | `+12` | **6**（`2` 预拍 + `4` S2） | **`2.0`** | **`2`** | 规则 B 在 `u=28..32 > lim=24` 时帧帧强剪至 `min_keep=2` |

---

## 四、针对该问题的下一版修复方案（`v5.7.4-rawpool-reconcile`）

- **CP 侧（`cp_hooks_a6700.S`）**：在 `0x01ABD944`（`STATE_BASE + 0x144`，`CP_VA_TAIL + 0x04`）新增 `raw_u_base` 基线字段；`cp_raw_pressure_hook` 计算 `eff_u = max(0, (alloc - free) - raw_u_base)` 后再送入水印记录与规则 B 判断（既消除 AP 已落盘回收帧的累计漂移，又保留连拍写卡期间对真实 RAW 池余量的保护）。
- **AP 侧（`pilot_precapture_ctrl.c`）**：
  1. 解析 `appFw` SD 写卡待落盘缓冲计数属性 `0x0998`（`num_of_writing_buffer_images_slot1`，getter `0x02F81938` → `0x08D3D850`）与 `0x0999`（`slot2`，getter `0x02F81960` → `0x08D3D860`）。
  2. 武装时若 CP+AP 写卡均空闲，将当前 `pool.alloc - pool.free` 写入 `CP_VA_TAIL + 0x04`（一并处理武装前先拍过普通 RAW 的场景）。
  3. 预拍武装期间（无论 `Collect Mode` 开或关）运行轻量后台对账线程（250 ms 轮询，disarm 时自动退出，不触碰只读采集线程）：仅在连续空闲稳定（`ctrl.st==0 && ctrl.q==0 && pool.ref==0 && active_tokens==0 && reg_set==0 && still_img_shoot==0 && still_shoot==0 && wbuf_s1<=0 && wbuf_s2<=0` 且 `raw_u` 稳定）后，将 `raw_u_base` 同步至最新 `raw_u`。

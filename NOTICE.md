# 第三方许可与署名说明 / Third-Party Notices & Attribution

## 1. 上游组件与设计署名 / Upstream Components & Design References

- **Pilot 菜单框架（`menu-ui/`、`include/pilot.h`）**
  - 来源：基于 **[Himpq/Pilot](https://github.com/Himpq/Pilot)**（`MIT License`）进行适配与扩展（新增原生系统语言 `0x05EA` 只读跟随、原厂 `[?]` 指南弹窗 `0x221`/`0x222` Hook 及双语实时回调）。
  - 完整 MIT 许可原文保留于 [`menu-ui/LICENSE`](menu-ui/LICENSE)。

- **预拍摄架构设计参考**
  - 上游架构参考：**`cjryrx/a7c2-precapture`（`v0.3.0-research`，非商业署名）**。本仓库围绕 Sony ILCE-6700（Ver.2.00）重新独立分析、验证了 AP/CP 内存偏移、状态洞穴与保护策略。

## 2. 商标与非关联声明 / Trademarks & Disclaimer

- Sony、α / Alpha、ILCE-6700 等名称与标识均为索尼集团公司（Sony Group Corporation）及其关联方商标。
- 本项目为独立技术研究与开源实验模块，与 Sony 官方无任何关联、赞助或背书关系。
- 使用本模块仅限个人学习与科研自测，所有风险由使用者自行承担（详见各阶段文档中的安全说明与急停机制）。

## 3. 无专有固件策略 / Zero Proprietary Firmware Policy

- 本仓库**不包含、也不分发**任何 Sony 原厂固件镜像、`appFw.so`、`cpapp-b` 分区二进制或其他受版权保护的原厂闭源二进制文件。
- `stage4-cp-hooks/` 中涉及原厂字节比对或 Unicorn 仿真的脚本默认要求用户自行准备合法来源的本地参考二进制，不会从本仓库下载或托管。

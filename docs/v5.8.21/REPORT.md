# v5.8.21 预拍快捷键显示

适用 Sony ILCE-6700 Ver.2.00。绑定预拍的照片自定义键进入选择器时，会直接高亮「启用/停用预拍摄」并显示原厂红点。原厂选项的红点在覆盖期间隐藏。把预拍改绑到其他键后，原厂选项会恢复红点。

用原厂 AP 菜单在 QEMU 中验证 C1、C2 定位、旧功能红点隐藏和改绑后的恢复。宿主 ASan/UBSan 回归通过 61 项，发布源码重编译出的两个模块与安装包逐字节一致。控制器与 v5.8.20 字节相同，沿用开机半按和图标等待逻辑。该版的实体机红点、开机对焦和剩余张数待复测。

- [当前 C1](evidence/c1-picker.png) · [当前 C2](evidence/c2-picker.png)
- [旧选项被覆盖时](evidence/c1-covered.png) · [改绑后原选项恢复](evidence/c1-stock-restored.png)
- [截图检查结果](evidence/verification.txt) · [宿主回归](evidence/host.log)

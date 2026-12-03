# 上游许可与署名 / Upstream licenses and attribution

## Himpq/Pilot

本项目依赖 Pilot 的 AP 模块 ABI v2 和 CP UIPC v4。AP ABI 的开发基线来自 Pilot v0.2.0，采用 MIT 许可。相机内菜单模块由 Pilot 的 Menu UI 改编，其 MIT 许可保留于本仓库。较新 Pilot 发行版请查阅对应版本的上游许可。\
This project depends on Pilot’s AP module ABI v2 and CP UIPC v4. The AP ABI baseline is Pilot v0.2.0, released under the MIT license. This project adapts Pilot’s Menu UI and retains its MIT license. Consult upstream for the license of each later Pilot release.

- [Himpq/Pilot](https://github.com/Himpq/Pilot)
- [Pilot v0.2.0 LICENSE](https://github.com/Himpq/Pilot/blob/v0.2.0/LICENSE)
- [Menu UI LICENSE](menu-ui/LICENSE)

预拍控制器和菜单扩展访问相机运行内存，模块配置保存在 SD 卡。本仓库提供预拍模块和自行构建的拍摄钩子。原厂固件镜像、AP/CP 分区镜像及 Pilot 刷写工具请从相应来源获取。\
The controller and menu extension access camera memory at runtime and store module settings on the SD card. This repository distributes the pre-capture modules and project-built capture hooks. Obtain factory firmware, AP/CP partition images, and Pilot flashing tools from their respective sources.

## 参考与商标 / References and trademarks

预拍摄架构参考 **cjryrx/a7c2-precapture v0.3.0-research**。本仓库的模块针对 ILCE-6700 Ver.2.00。Sony、α、Alpha 和 ILCE-6700 是 Sony 集团及其关联方的商标。本项目为独立项目，与 Sony 无隶属或赞助关系。\
The pre-capture architecture drew on **cjryrx/a7c2-precapture v0.3.0-research**. The modules in this repository target the ILCE-6700 Ver.2.00. Sony, α, Alpha, and ILCE-6700 are trademarks of Sony Group and its affiliates. This independent project has no affiliation with or endorsement from Sony.

[Pilot 刷写风险与责任 / Pilot flashing risks and liability](README.md#兼容性与-pilot-依赖--compatibility-and-pilot-dependency)

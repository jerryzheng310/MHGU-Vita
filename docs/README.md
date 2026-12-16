# MHGU-Vita 文档入口

当前主线为 Switch 1.4.0 → Vita ARMv7-A 静态重编译。先按任务选择入口。旧资料中的版本号、绝对路径和资源数量只适用于当时记录的构建。

| 任务 | 入口 |
| --- | --- |
| 接手 v320，安装、恢复存档和定位问题 | [主线交接](mainline-handoff.md) |
| 安装依赖，重新生成、交叉编译和打包 | [开发环境与构建](build-vita.md) |
| 准备输入，校验版本，导出全部 ARC，转换可运行子集 | [游戏资产提取](game-assets.md) |
| 核对完成度和下一项工作 | [状态](status.md) · [计划](plan.md) · [决定](decisions.md) |
| 理解产品边界和实机确认流程 | [要求](requirements.md) · [输入](psv-interaction-spec.md) · [实机](vita-smoke-test.md) · [项目规则](../AGENTS.md) |

## 技术索引

- 代码组织见[参考库复用](mhgu-recomp-reuse.md)、[模块映射](engine-layer-map.md)、[Switch API 适配](compatibility/README.md)和[内存预算](memory.md)。
- 离线格式见[容器与资源](formats/switch-arc-tex-mod-gui.md)、[启动成员](formats/boot-member-streams.md)、[基础包](formats/offline-boot.md)和[SPK 键](formats/title-spk-key.md)。
- 原版界面见[GUI 消费](formats/title-gui-consumption.md)、[菜单选中条](formats/title-gui-menu-strips.md)和[建角与脸部材质](formats/title-player-creation.md)。
- 媒体见[原生媒体](native-media.md)、[播放技术基线](native-movie-playback.md)和[标题音源](formats/title-audio-source.md)。
- 早期场景原理见[图形](graphics.md)、[纹理](textures.md)和[Scene64 实机证据](evidence/vita-native-scene-accepted-v64-v1/README.md)。更早资料见[历史归档](archive/README.md)与[初期启动记录](mainline-resume.md)。历史证据中的构建路径不保证仍有二进制文件。

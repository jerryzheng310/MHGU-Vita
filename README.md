# MHGU-Vita

把 Switch MHGU 1.4.0 的 AArch32 代码静态重编译到 PS Vita。程序用 VitaSDK 的原生 GXM 绘制，资源在开发机转换。构建需要自备匹配的原始输入和本地工具链。

**当前节点为 v320。** 在 Linux Vita3K 已看到开场 CG、原版菜单、选档和 3D 建角。建角约 12–13 FPS，完整进村、音频和实体 PSV 主线仍待验证。

1. [接手项目、安装和复测](docs/mainline-handoff.md)
2. [准备开发机并从源码构建](docs/build-vita.md)
3. [提取完整游戏资产并生成运行资源](docs/game-assets.md)
4. [文档索引](docs/README.md) · [下一步](docs/plan.md) · [项目工作规则](AGENTS.md)

Git 不包含本次交付的 VPK、资源 ZIP、原始游戏文件、密钥、运行日志或个人存档。安装时需要 v320 程序、v297 基础资源和 v319 覆盖资源。

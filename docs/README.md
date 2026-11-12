# MHGU-Vita 文档入口

把 Switch MHGU 1.4.0 的 AArch32 代码按 AOT 静态重编译搬到 PS Vita，跑原版 CG → 菜单 → 选档 → 建角 → 进村。

**当前一行**：v64 诊断包在实体 PSV 显示原资源场景（龙／地图／天空贴图正常，用户确认；56 Draw
成功、55 个原 Draw pair）；这是诊断场景，不是完整游戏流程。完整归档 `switch-1.4-v131`（414 对象、
零警告）；游戏启动链尚未从入口调用，设备验收仍 0/5。

| 文档 | 用途 |
| --- | --- |
| [要求](requirements.md) | 目标、硬性边界、验收分工 |
| [当前计划](plan.md) | 唯一有效的任务队列（RomFS/boot 监管 → 原版 CG → 菜单） |
| [实际状态](status.md) | 当前盘面、v64 已验收／未验收边界 |
| [当前决定](decisions.md) | 当前已核决定与历史入口 |
| [图形路线](graphics.md) | v64 逐 Draw uniform、GXM 诊断场景、骨线边界 |
| [纹理路线](textures.md) | Tegra→linear→GXM swizzle、46 texture／44 mesh、未闭合项 |
| [内存与显存](memory.md) | 256／112 MiB 预算、短授予策略、流式驻留 |
| [基准复用](mhgu-recomp-reuse.md) | 基准 path→角色→Vita 接缝，既有代码分类 |
| [模块映射](engine-layer-map.md) | 生成器→生成函数→runtime／HLE／平台 的对应关系 |
| [Switch API 适配](compatibility/README.md) | 系统接口角色 → Vita 落的落点与状态 |
| [本机环境](vita-environment.md) | SDK、工具链、构建命令 |
| [实机确认约定](vita-smoke-test.md) | 用户上机确认与资源交付方式 |
| [单屏与输入](psv-interaction-spec.md) | 原版 UI／输入的边界 |
| [Switch 资源格式](formats/switch-arc-tex-mod-gui.md) | ARC／TEX1／MOD／GUI 实测笔记 |
| [历史归档](archive/README.md) | 旧版 graphics／textures／status 快照；非当前操作指南 |
| [AGENTS.md](../AGENTS.md) | 项目规则：基准、分工、提交 |

v64 证据：[实机验收](evidence/vita-native-scene-accepted-v64-v1/README.md)。历史过程与逐轮失败只在
`git log`、`docs/evidence/` 与 `docs/archive/`，不在本目录重复。

## 分工

功能验收由用户在实体 PSV 确认；父会话只做代码审查与 Vita 交叉编译／产物检查。调用环境只参考本机
VitaSDK 与指定 biko3-vita（toolchains 仅离线）；shader 本项目重写，不复制。原始资源、`references/`、
用户 `debug/`、历史证据与旧包不删不改。

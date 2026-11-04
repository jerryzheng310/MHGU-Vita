# MHGU-Vita 文档入口

**代码基准：`references/MHGURecomp`（只读）的 AOT 静态重编译 —— 复用优先，不重复手写基准已有的原函数。** 移植不做 JIT，也不把运行时取指／解码或逐指令解释器当交付；基准里可选的解释回退在 Vita 生产必须关闭／不链接。

**第一版目标不变**：原版 CG → 原版菜单 → 选档 → 建角 → 进村，含 CG 音画同步、菜单／村庄 BGM 与必要音效；图形由 PSV GPU／原生 GXM 承担，shader 本项目重写。资源 `ux0:/data/mhxx/data`，程序 VPK 与纯资源 ZIP 分开。

**一行现状**：Vita 生产入口仍链接旧 A32 解码器（`src/app/vita_main.c`）；`src/recompiled/` 手写模块未接生产；本地无生成的游戏 C；CG／菜单／GXM／音频均未设备验收。下一实机节点是原版 CG → 可操作原版菜单（含音效）。

| 文档 | 用途 |
| --- | --- |
| [要求](requirements.md) | 目标、边界、验收与分工 |
| [当前计划](psv-port-plan.md) | 唯一有效任务队列 |
| [实际状态](implementation-status.md) | 事实表：有什么、缺什么、未验收什么 |
| [MHGURecomp 基准复用](mhgu-recomp-reuse.md) | 基准 path→角色→Vita 接缝，以及既有手写模块的保留分类 |
| [模块映射](engine-layer-map.md) | 生成器→生成函数→runtime／services／platform／图形影片 的对应关系 |
| [本机环境](vita-environment.md) | 已核实的 SDK、离线工具链与真实边界 |
| [重大变动记录](changes.md) | 当前决定与历史入口 |
| [实机确认约定](vita-smoke-test.md) | 用户上机功能确认与资源复制方式 |
| [单屏与输入](psv-interaction-spec.md) | 保留原版 UI／输入的边界 |
| [AGENTS.md](../AGENTS.md) | 项目规则：基准、分工、副本、提交 |

## 历史与技术参考（不是当前待办）

- [3DS 输入事实简表](mhxx-3ds-pack-analysis.md)：旧 3DS 解包产物的身份与技术事实，不是当前 Switch 1.4 基准的输入规格。
- [资源格式](formats/arc-tex-mod-mrl-lmt.md) · [CRO](formats/cro.md) · [兼容模型资料](compatibility/README.md)：格式／工具与技术资料，按需要查阅。
- 历史证据（宿主检查数、旧底座包、逐轮失败）留在 `evidence/` 与 Git，不在当前页重复。

## 分工

父会话只做代码审查与必要编译／产物检查；功能验收由用户在实体 PSV 确认；不扩测试、不为证明另建基座。调用环境仍只参考本机 VitaSDK 与指定 biko3-vita，toolchains 仅离线，shader 本项目重写不复制。原始资源、`references/`、用户 `debug/`、历史证据与旧包不删不改。

# MHGU-Vita — 基于静态重编译的 PS Vita 移植

**代码基准是 `references/MHGURecomp` 的 AOT 静态重编译**（Switch MHGU 1.4.0，32 位 ARM→C，Windows／Linux／Android ＋ Vulkan）。本项目**优先复用**基准的生成管线与原函数，只补 Vita 侧适配；基准地图见 [基准复用地图](docs/mhgu-recomp-reuse.md)。

- **目标**：原版 CG → 原版菜单 → 选档 → 建角 → 进村，含 CG 音画同步、菜单／村庄 BGM 与必要音效。图形走 PSV GPU／原生 GXM，shader 本项目重写。
- **真实现状**：Vita 生产入口仍编旧逐指令解码器（根 `Makefile` 的 `vita-runtime` → `tools/vita/build_runtime.py` → `src/runtime/Makefile`，入口 `src/app/vita_main.c`，其注释明确按 PC 解码执行）。`src/recompiled/` 手写切片只被 `tests/recompiled/Makefile` 引用，未接生产。本地没有 `generated/` 生成游戏 C。GXM、CG 音视频、菜单与五场景均未做设备验收。
- **下一节点**：原版 CG → 可操作原版菜单（带音效），由用户实机确认；不发按函数／指令停点的复测包。
- **资源与交付**：资源根 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`；程序 VPK 与纯资源 ZIP 分开，用户原始资源不进 VPK。

索引：[文档入口](docs/README.md) · [要求](docs/requirements.md) · [当前计划](docs/psv-port-plan.md) · [实际状态](docs/implementation-status.md) · [基准复用](docs/mhgu-recomp-reuse.md) · [模块映射](docs/engine-layer-map.md) · [本机环境](docs/vita-environment.md) · [变动记录](docs/changes.md) · [AGENTS](AGENTS.md)

父会话只做代码审查与必要编译／产物检查，功能验收由用户上机确认；不扩测试工程。原始资源、`references/`、用户 debug、历史证据与旧包不动。

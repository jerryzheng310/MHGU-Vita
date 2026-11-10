# MHGU-Vita — 基于静态重编译的 PS Vita 移植

把 Switch MHGU 1.4.0 的 32 位 ARM（AArch32）代码按 AOT 静态重编译搬到 PS Vita，跑原版内容：
**原版 CG → 原版菜单 → 选档 → 建角 → 进村**，含音画同步与 Switch 原版单屏 UI。

- **代码基准**：只读的 `references/MHGURecomp`（审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）。
  复用其生成器、runtime 与游戏代码，本项目只补 Vita 侧适配，目标处理器是 ARMv7-A／Cortex-A9。
- **输入**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main BuildID
  `fb08f1d2…`）＋ `references/repacks/switch_pack/updated/romfs/nativeNX/`。用户原件保留不动。
- **系统接口**：Horizon SVC／nnSDK 按 Switch 语义接 VitaSDK。**图形不做 NVN 翻译**：NVN 入口只作
  场景提取，渲染用原生 GXM 自建，shader 自写并离线编 GXP；纹理离线转 GXM 可采样格式。
- **现状**：生成链与 ARM 静态归档已跑通（`gen-game`／`vita-game`／`link`）；启动库、Kernel／Dispatch、
  FS、IPC、时间、输入、GXM context 所有权都已编入归档。**当前入口是纹理格式探针**
  （`src/platform/vita/aot_main.c` → `gxm_menu_show_ubc`），游戏启动链没有在这条入口上跑；
  旧解码线（`src/runtime/` → `src/app/vita_main.c`）仍在根 `Makefile` 里，不是本路线。
  设备验收 0/5 场景，没有可运行的游戏 VPK。
- **下一节点**：纹理路线收口（UBC3 直通探针一次真机读数）→ 恢复游戏入口 → 原版 CG 与可操作菜单。

索引：[文档入口](docs/README.md) · [要求](docs/requirements.md) · [计划](docs/plan.md) ·
[实际状态](docs/status.md) · [当前决定](docs/decisions.md) · [图形](docs/graphics.md) ·
[纹理](docs/textures.md) · [内存](docs/memory.md) · [基准复用](docs/mhgu-recomp-reuse.md) ·
[模块映射](docs/engine-layer-map.md) · [Switch API 适配](docs/compatibility/README.md) ·
[本机环境](docs/vita-environment.md) · [AGENTS](AGENTS.md)

功能验收由用户上机确认；不做基准 PC／Android 路线的重编译或运行对照。原始资源、`references/`、
用户 `debug/`、历史证据与旧包不删不改。

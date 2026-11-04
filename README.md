# MHGU-Vita — 基于静态重编译的 PS Vita 移植

**代码基准是 `references/MHGURecomp` 的 AOT 静态重编译**（只读，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`：Switch MHGU 1.4.0 的 32 位 ARM（AArch32）→C）。本项目直接复用其生成器、runtime 与原函数，只补 Vita 侧适配，目标处理器是 VitaSDK 的 ARMv7-A／Cortex-A9；基准地图见 [基准复用地图](docs/mhgu-recomp-reuse.md)。

- **系统 API 只按 Switch 侧移植**：Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 对接 VitaSDK；图形按 Switch NVN 后端语义适配原生 GXM，shader 本项目自写；文件／线程／同步／时间／输入／音频按 Switch 接口语义接真实 Vita 能力。接缝索引见 [Switch API 适配](docs/compatibility/README.md)。
- **输入已匹配**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main 完整 BuildID `fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000`，元数据 `references/repacks/switch_pack/modules.json`），资源 `references/repacks/switch_pack/updated/romfs/nativeNX/`；用户原件保留不主动改删。
- **目标**：原版 CG → 原版菜单 → 选档 → 建角 → 进村，含 CG 音画同步、菜单／村庄 BGM 与必要音效、Switch 原版单屏 UI 与真实 GPU。
- **真实现状**：`gen-game`／`vita-game` **已实际跑通** —— 项目维护的基准副本 `tools/aot/gen.py` 生成全部 main／sdk C，Clang 的 ARM 前端＋VitaSDK sysroot／ABI 编出静态归档 `libmhgugame.a`（ARMv7 硬浮点对象，不是 ELF／VPK，无最终链接、不可运行）；Vita 生产入口仍编旧逐指令解码器（`src/app/vita_main.c` → `src/runtime/Makefile`），`src/recompiled/` 手写切片未接生产、停止扩写。GXM、CG 音视频、菜单与五场景均未做设备验收，**仍没有可运行的游戏**。产物路径／SHA、通用发射修复与待接入边界只写在[实际状态](docs/implementation-status.md)。
- **本批 FS／ROMFS provider**：维护副本新增 `src/aot/runtime/{fs,romfs}.c`、`src/aot/include/romfs.h`（MIT 保留）；原 `nn::fs` guest SDK→`fsp-srv`→虚拟 RomFS，不新增 FS HLE，按原 hash／header／table／layout 与按需原文件读取，去 mod 叠加／arcmerge／bonus 合成，不改 game 函数、不是解释器，盘上原资源／DLC 不动。服务注册现有 `sm:`＋`fsp-srv`，HID／时间／AM／audio 仍缺；cmd22、临时文件 live 时 Commit、journal 递归 Delete/Clean、同 root 并行挂载均显式非 0，roots 仅 API 约定。**仍无 boot caller**，生产入口是旧解码器。产物、SHA 与边界只在[实际状态](docs/implementation-status.md)。
- **下一节点**：接真实启动链（memory→静态表→Loader→Kernel→Dispatch→fsRoots→原 `nn::init::Start`）与时间／HID／Applet／存档缺口，再到 GXM／AV 与原版 CG → 可操作原版菜单（带音效）由用户实机确认。
- **资源与交付**：资源根 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`（只是目录名）；程序 VPK 与纯资源 ZIP 分开，用户原始资源不进 VPK。

索引：[文档入口](docs/README.md) · [要求](docs/requirements.md) · [当前计划](docs/psv-port-plan.md) · [实际状态](docs/implementation-status.md) · [基准复用](docs/mhgu-recomp-reuse.md) · [模块映射](docs/engine-layer-map.md) · [Switch API 适配](docs/compatibility/README.md) · [本机环境](docs/vita-environment.md) · [变动记录](docs/changes.md) · [AGENTS](AGENTS.md)

功能验收由用户上机确认；不做基准 PC／Android 路线的重编译或运行对照。原始资源、`references/`、用户 debug、历史证据与旧包不动。

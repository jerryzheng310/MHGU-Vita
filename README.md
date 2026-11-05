# MHGU-Vita — 基于静态重编译的 PS Vita 移植

**代码基准是 `references/MHGURecomp` 的 AOT 静态重编译**（只读，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`：Switch MHGU 1.4.0 的 32 位 ARM（AArch32）→C）。本项目直接复用其生成器、runtime 与原函数，只补 Vita 侧适配，目标处理器是 VitaSDK 的 ARMv7-A／Cortex-A9；基准地图见 [基准复用地图](docs/mhgu-recomp-reuse.md)。

- **系统 API 只按 Switch 侧移植**：Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 对接 VitaSDK；图形按 Switch NVN 后端语义适配原生 GXM，shader 本项目自写；文件／线程／同步／时间／输入／音频按 Switch 接口语义接真实 Vita 能力。接缝索引见 [Switch API 适配](docs/compatibility/README.md)。
- **输入已匹配**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main 完整 BuildID `fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000`，元数据 `references/repacks/switch_pack/modules.json`），资源 `references/repacks/switch_pack/updated/romfs/nativeNX/`；用户原件保留不主动改删。
- **目标**：原版 CG → 原版菜单 → 选档 → 建角 → 进村，含 CG 音画同步、菜单／村庄 BGM 与必要音效、Switch 原版单屏 UI 与真实 GPU。
- **真实现状**：`gen-game`／`vita-game` **已实际跑通** —— 项目维护的基准副本 `tools/aot/gen.py` 生成全部 main／sdk C，Clang 的 ARM 前端＋VitaSDK sysroot／ABI 编出静态归档 `libmhgugame.a`（ARMv7 硬浮点对象，不是 ELF／VPK，无最终链接、不可运行）；Vita 生产入口仍编旧逐指令解码器（`src/app/vita_main.c` → `src/runtime/Makefile`），`src/recompiled/` 手写切片未接生产、停止扩写。GXM、CG 音视频、菜单与五场景均未做设备验收，**仍没有可运行的游戏**。产物路径／SHA、通用发射修复与待接入边界只写在[实际状态](docs/implementation-status.md)。
- **本批 Native 共享内存 lease**：`src/aot/include/aot_memory.h`、`src/platform/vita/aot_memory.c`、`src/aot/include/kernel.h`、`src/aot/runtime/kernel.c` 把 NativeService 创建的共享对象接到真实 `sceKernelAllocMemBlock(USER_RW)` lease；Horizon `MapSharedMemory`(0x13)／`UnmapSharedMemory`(0x14) 按匹配 sdk.nso 的公开 wrapper＋实际 `_UnmapEjPvj` PLT relocation 的真实 ABI 实现。`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍非 0 不支持；服务现有 `sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`，时间已接真 RTC64／steady／随机 source ID／原生 NetworkTick，输入 HLE 已接真实 SceCtrl（仅 Npad0 FullKey，未实机确认），raw `hid` IPC 服务与共享 ring 仍未注册、未实现。FS 的 cmd22、临时文件 live 时 Commit、journal 递归 Delete/Clean、同 root 并行挂载限制不变。**仍无 boot caller**，生产入口是旧解码器。产物、SHA 与证据只在[实际状态](docs/implementation-status.md)。
- **本批 真实 Vita 输入 HLE**：`src/aot/hle/input.c` 保留 30 个原 `nn::hid` HLE 名，Npad getter 接真实 Vita SceCtrl 采样（`sceCtrlSetSamplingMode`／`sceCtrlPeekBufferPositive`／`sceCtrlReadBufferPositive`）；只有真实新 frame 或 raw 变化才推进 seq，0 count 缓存／noSample 不造进展。当前只映射 BuiltinPort0 的 Npad0 FullKey，其它 id／style 全 0 无设备包；sensor／actuator handles 计数 0、未发 handle 的消费者 fail closed。面键物理方位与摇杆 y-up 是 adapter 策略，尚未实机确认，不声称操控已可用；产物身份见[实际状态](docs/implementation-status.md)。
- **下一节点**：接真实启动链与 SDK 初始化，按实际调用补齐剩余服务与 GXM／音视频资源，再进入原启动链 memory→静态表→Loader→Kernel→Dispatch→fsRoots→原 `nn::init::Start`；不造 dummyMain，不覆旧受保护的 `Makefile`。CG／menu／save／create／village 0/5 未验收，无可运行 GameVPK。
- **资源与交付**：资源根 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`（只是目录名）；程序 VPK 与纯资源 ZIP 分开，用户原始资源不进 VPK。

索引：[文档入口](docs/README.md) · [要求](docs/requirements.md) · [当前计划](docs/psv-port-plan.md) · [实际状态](docs/implementation-status.md) · [基准复用](docs/mhgu-recomp-reuse.md) · [模块映射](docs/engine-layer-map.md) · [Switch API 适配](docs/compatibility/README.md) · [本机环境](docs/vita-environment.md) · [变动记录](docs/changes.md) · [AGENTS](AGENTS.md)

功能验收由用户上机确认；不做基准 PC／Android 路线的重编译或运行对照。原始资源、`references/`、用户 debug、历史证据与旧包不动。

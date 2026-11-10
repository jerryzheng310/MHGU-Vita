# MHGU-Vita 文档入口

**代码基准：`references/MHGURecomp`（只读）的 AOT 静态重编译 —— Switch MHGU 1.4.0 的 32 位 ARM（AArch32）→C，复用优先，不重复手写基准已有的原函数。** 移植不做 JIT，运行时取指／解码与可选解释回退在 Vita 生产不链接。

**系统 API 唯一主线是 Switch → VitaSDK**：Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 对接 VitaSDK；图形不做 NVN 翻译：NVN 入口只作场景提取，渲染能力按 3DS 级自建、shader 项目自写并用 open-shacccg 离线编 GXP，纹理离线预转 ETC1；文件／线程／同步／时间／输入／音频按 Switch 接口语义接真实 Vita 能力。索引见 [Switch API 适配](compatibility/README.md)。

**匹配的输入已找到**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}` ＋ `references/repacks/switch_pack/modules.json`，资源 `references/repacks/switch_pack/updated/romfs/nativeNX/`；用户原件保留。

**第一版目标**：原版 CG → 原版菜单 → 选档 → 建角 → 进村，含 CG 音画同步、菜单／村庄 BGM 与必要音效、Switch 原版单屏 UI 与真实 GPU。资源根 `ux0:/data/mhxx/data`，程序 VPK 与纯资源 ZIP 分开。

**一行现状**：`gen-game`／`vita-game` 已实际跑通，项目维护的基准生成器副本已产出 main／sdk C 与 ARM 静态归档 `libmhgugame.a`，并用 `link` 子命令静态链接出 production ELF（**无 SELF／VPK、未部署未执行**）；AOT 生产入口是独立的 `src/platform/vita/aot_main.c`（单次真实 `rt_boot_start` 调用），根 `Makefile` 的历史 `vita-runtime` 目标仍链接旧解码执行器（`src/app/vita_main.c`），不是 AOT 主线，`src/recompiled/` 手写模块未接生产；CG／菜单／GXM／音频均未设备验收。产物、通用发射修复与待接入边界只写在[实际状态](implementation-status.md)。下一实机节点是原版 CG → 可操作原版菜单（含音效）。

**本批 Native 共享内存 lease**：`src/aot/include/{aot_memory.h,kernel.h}` 与 `src/platform/vita/aot_memory.c`、`src/aot/runtime/kernel.c` 把 NativeService 创建的共享对象接到真实 `sceKernelAllocMemBlock(USER_RW)` lease；Horizon `MapSharedMemory`(0x13)／`UnmapSharedMemory`(0x14) 按匹配 sdk.nso 的公开 wrapper＋实际 `_UnmapEjPvj` PLT relocation 的真实 ABI 实现。`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍非 0 不支持；服务注册现有 `sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`，时间已接真 RTC64／steady／随机 source ID／原生 NetworkTick，输入 HLE 已接真实 SceCtrl（仅 Npad0 FullKey，未实机确认），raw `hid` IPC 服务与共享 ring 仍未注册、未实现。FS 的 cmd22、临时文件 live 时 Commit、journal 递归 Delete/Clean、同 root 并行挂载限制不变。启动库内部接线（memory→静态表→Loader→Kernel→Dispatch→真实 fsRoots→time／input Native init→实际 NPDM→原 `nn::init::Start`＋原 rtld callbacks）已实现并编入归档，AOT 生产入口包含一次真实 `rt_boot_start` 调用并已静态链接（ELF 未执行）；未设备执行 SDK 初始化。产物与证据见[实际状态](implementation-status.md)。

| 文档 | 用途 |
| --- | --- |
| [要求](requirements.md) | 目标、边界、验收与分工 |
| [当前计划](psv-port-plan.md) | 唯一有效任务队列 |
| [实际状态](implementation-status.md) | 事实表：有什么、缺什么、未验收什么 |
| [MHGURecomp 基准复用](mhgu-recomp-reuse.md) | 基准 path→角色→Vita 接缝，以及既有代码的保留分类 |
| [模块映射](engine-layer-map.md) | 生成器→生成函数→runtime／HLE／平台／图形影片 的对应关系 |
| [图形路线](graphics-architecture.md) | 3DS 级能力 + Switch 资产：分层、缺口、里程碑与验收口径 |
| [UBC 路线真机验证](ubc-route-verification.md) | GXM 收不收原版 BC3：探针设计、真机墙账与错误码、构建装机、日志判读、判决分支 |
| [Switch API 适配](compatibility/README.md) | Switch 系统接口角色 → Vita 侧落点与状态 |
| [本机环境](vita-environment.md) | 已核实的 SDK、离线工具链与真实边界 |
| [重大变动记录](changes.md) | 当前决定与历史入口 |
| [实机确认约定](vita-smoke-test.md) | 用户上机功能确认与资源复制方式 |
| [单屏与输入](psv-interaction-spec.md) | 原版 UI／输入的边界 |
| [资源格式](formats/arc-tex-mod-mrl-lmt.md) | 3DS 资源容器与贴图／模型格式笔记 |
| [Switch 资源格式](formats/switch-arc-tex-mod-gui.md) | Switch 1.4.0 实测：ARC 普查、TEX1、MOD 0xD4、GUI／GFD，含已证／未解判定法 |
| [AGENTS.md](../AGENTS.md) | 项目规则：基准、分工、副本、提交 |

历史运行记录、旧底座包与逐轮失败留在 `evidence/` 与 Git，不在当前页重复，也不作为当前规范。

## 分工

功能验收由用户在实体 PSV 确认。调用环境只参考本机 VitaSDK 与指定 biko3-vita，toolchains 仅离线，shader 本项目重写不复制。原始资源、`references/`、用户 `debug/`、历史证据与旧包不删不改。

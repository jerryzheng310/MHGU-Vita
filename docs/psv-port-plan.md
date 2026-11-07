# 当前实施计划（唯一有效队列）

目标与验收见[要求](requirements.md)，事实盘面见[实际状态](implementation-status.md)，基准细节见[MHGURecomp 基准复用](mhgu-recomp-reuse.md)，系统接口角色见 [Switch API 适配](compatibility/README.md)。本页只列当前有效任务；历史留在 `evidence/` 与 Git。

## 任务队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **生成游戏 C 与 ARM 归档：已完成；Loader／静态表绑定已实现并编入；AOT 生产 ELF 静态链接已核，设备接入未验收**。已用匹配的 Switch 输入跑项目维护的基准副本 `tools/aot/gen.py`（经 `tools/vita/gen_game.py` 与根 `Makefile` 的 `gen-game`／`vita-game`：`main` 基址 `0x200000`、`sdk` 基址 `0x2400000`、基准 `hle_symbols`，输出到 fresh build 目录），生成全部 main／sdk C 与静态函数表，并连同基准 `tools/gamelib_entry.c`、Loader／staticBinder／Kernel／Dispatch、HLE libc、输入 HLE、IPC／SM 核心、FS／ROMFS provider 与 Native 共享 lease 编成 `libmhgugame.a`（对象数／SHA 见[实际状态](implementation-status.md)）；`src/aot/runtime/boot.c` 已在库内部串 `mhgu_aot_init`／静态表／Loader／Kernel／Dispatch／fsRoots／实际 NPDM／原 `nn::init::Start`，AOT 生产入口 `src/platform/vita/aot_main.c` 含一次真实 `rt_boot_start` 调用、`link` 已静态链接出 production ELF；根 `Makefile` 的历史 `vita-runtime` 目标仍是旧解码后端 | 生成 C 与 ARM 静态归档实际存在并可检查（**已达成**）；不改只读参考工程、不提交游戏文件／生成 C（已遵守）。**已达成（仅静态）**：AOT 线静态链接进生产入口并由入口调用 `rt_boot_start`。**未达成**：production ELF 执行／SELF／VPK／设备运行；旧 `vita-runtime` 只保留为历史目标 |
| 2 | **32 位地址与内存静态接入：CPU 访存桥、backing 与 Loader 已编译接入**：`src/aot/include/cpu.h`／`aot_memory.h` 的 LD／ST 按宽度读写并分片、原子访存真实对齐，本地 CPU 路径已去掉固定 `GUEST_BASE` 偏置；`src/platform/vita/aot_memory.c` 用真实 SDK 内存块，复用 `native_mutex` 的 SceLwMutex。Loader `src/aot/runtime/loader.c` 走真实 NSO／MOD0 与 main／sdk 三 native 视图，RW 填充、重定位、关 pin 后 exact-view protect text RX／ro R／data RW（细节见[实际状态](implementation-status.md)）；`mhgu_aot_protect_view` 只记 guest metadata，不把 native USER_RW 宣称为可执行保护，也不支持通用 SVC 子区间 split。Kernel／Dispatch／VM／native 线程、HLE libc、IPC／SM 核心、FS／ROMFS provider 与 NativeService shared lease 已实现并编入库（QueryMemory／protect／map、Ticks、TLS 与 pthread 路径、guest libc／AEABI、IPC transport `sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`、真实 time provider（RTC64／steady／NetworkTick）、虚拟 RomFS、真实 USER_RW lease 与 Horizon 0x13／0x14）；`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍不支持，原始 HID IPC／共享 ring 与 AM／audio 等服务仍未实现，FS 有显式限制。下一项：按实际 SDK 初始化补真实 AM／appletOE、Native GXM 与音视频／media／同步闭合，不造 dummyMain／空成功 stub；guest 内存容量按实际预算返回 | guest 地址／堆／栈布局落到代码且由真实 map 调用生效；静态链接产物身份明确；不以地址截断替代实际映射，不引入解释回退。当前源码与静态链接已接入，production ELF 未执行、未上机 |
| 3 | **Switch 系统接口接 VitaSDK**：按 Switch Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 的语义接真实 Vita 能力（文件、线程、同步、时间、输入、音频）；`plat_*` 只补 OS 抽象的 Vita 实现体；关闭／不链接基准解释回退 | 以构建配置与产物符号证明生产不再链接旧解码后端与解释回退；各接口角色各有真实实现或明确缺口 |
| 4 | **图形与音／视频（方向已调整）**：不做 NVN 翻译，NVN 入口只作场景提取；渲染能力按 3DS 级自建，shader 项目自写并用 open-shacccg 离线编 GXP，纹理离线预转 ETC1；资产仍用 Switch `nativeNX`。四步：M1 只读清单（纹理格式分布／材质族／uniform 形状）→ M2 debug 场景（角色可操作＋武器＋怪物，验证 uniform 逆向）→ M3 CG 音画 → M4 菜单／存档／建角／村庄。音频输出与同步同期接入 | M1 只交可核清单；M2 起由用户实机确认（角色可动、武器与怪物可见、贴图不错乱，不要求像素级一致）；规范见[图形路线](graphics-architecture.md) |
| 5 | **CG → 可操作原版菜单** | 用户实机确认：正常 CG 音画、可操作原版菜单带 BGM／音效。这是下一个正常实机节点 |
| 6 | 后续：选档 → 建角 → 进村，及存档读写与所需模块／资源 | 逐项以真实画面、声音与操作验收 |

## 生产入口替换（贯穿第 1—3 项）

当前根 `Makefile` 的 `vita-runtime` → `tools/vita/build_runtime.py` → `src/runtime/Makefile` 仍编旧解码执行器，入口 `src/app/vita_main.c`。Loader／staticBinder／Kernel／Dispatch、HLE libc、输入 HLE、IPC／SM 核心、真实 time provider、FS／ROMFS provider 与 NativeService shared lease 已有实现并编入库；`src/aot/runtime/boot.c` 已在库内部串 memoryInit／gamelibLoad／loaderLoad／kernelInit／dispatchInit／fsRoots／实际 NPDM／原 nn::init::Start 与两个原 rtld callback，但 AOT 生产入口 `src/platform/vita/aot_main.c` 已含一次真实 `rt_boot_start` 调用并静态链接出 production ELF；历史 `vita-runtime` 目标未改；时间已接（真 RTC64／steady／NetworkTick），输入 HLE 已保留 30 个原名并接真实 SceCtrl 采样（当前仅 Npad0 FullKey），原始 HID IPC／共享 ring 与 AM／audio 等服务未接，FS 有显式限制。替换为生成函数后，须以实际构建配置与产物符号证明未再链接该后端；不以文档声明代替。

## 边界

- 复用优先：基准已有的原函数不在本项目重复手写；本项目既有代码的分类与保留理由见[基准复用](mhgu-recomp-reuse.md)，`references/` 始终只读。
- 输入按已匹配的 Switch pack 推进；所有用户原件保留，不主动改删。
- 资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`、程序 VPK 与纯资源 ZIP 分开，本轮不变。
- 只做当前功能必要的编译／链接／最小核验；不新建测试基座、不扩报告工程，也不做基准 PC／Android 路线的重编译或运行对照。

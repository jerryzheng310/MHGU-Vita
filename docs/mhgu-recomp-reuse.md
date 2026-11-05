# MHGURecomp 基准复用地图与保留评估

基准 `references/MHGURecomp` **始终只读**；代码审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`。

> **复用优先。** 基准已有或可由其生成器产出的原函数，不在本项目重复手写。移植代码写在**本项目自己的可维护源**里（引用／移植／适配），不往 `references/` 里写，也不把改动回灌到参考工程。

## 1. path → 角色 → Vita 改造接缝

| 基准路径 | 角色（已核对） | Vita 侧接缝／状态 |
| --- | --- | --- |
| `README.md:30-32`、`docs/STATUS.md:9` | 口径：Switch MHGU 1.4.0、`NX-NXFP2-a32`、NintendoSDK 4.4.2、32 位 ARM（AArch32）→C、Windows／Linux／Android、Vulkan | **输入已匹配**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main 完整 BuildID `fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000`）、元数据 `references/repacks/switch_pack/modules.json`、资源 `references/repacks/switch_pack/updated/romfs/nativeNX/`。所有用户原件保留，不主动改删 |
| `Makefile`（`make gen GAME=`）、`tools/gen.py` | 生成器产 `generated/main_NNN.c`／`sdk_NNN.c`；仓库从不提交游戏文件与生成 C | 基准仓库自身的 `generated/` 仍不存在也不需存在；本项目维护副本位于 `tools/aot/`，保留 MIT 许可；neon／nso 原样复用，`gen.py` 增加显式原指令策略（`--original-instructions`，默认关，generate 总显式传；Lifter 先解原 word 并在 44 个已知 site 校验，仅 PATCHES replacement 条件化，14 项上游扩展 hook 不注入；原 PATCHES／EMJUMP 地址表不新增 case，`--hle` 入口仍仅 sdk），lifter 增加寄存器对越界检查。`tools/vita/gen_game.py` 的 `gen-game` 已使用该副本**实际生成成功**，输出在 `build/` 下的 fresh 目录且不提交，`references/` 只读不回灌。产物是静态归档 `libmhgugame.a`（不是 ELF／VPK），产物事实见[实际状态](implementation-status.md) |
| `runtime/main.c` | `main → boot → gamelib_load → loader_load → kernel_init → dispatch_init → nn::init::Start` | 入口形态改成 Vita 静态可执行；`loader_load`／`gamelib_load`、Kernel／Dispatch、HLE libc、IPC／SM 核心与 FS provider 已有实现并编入库；`src/aot/runtime/boot.c` 已在库内部从 `main` 侧把 `gamelib_load`／`loader_load`／`kernel_init`／`dispatch_init`／真实 fsRoots／实际 NPDM 串到原 `nn::init::Start` 与两个原 rtld callback，AOT 生产 Native 入口 `src/platform/vita/aot_main.c` 已包含一次真实 `rt_boot_start` 调用并静态链接进 production ELF（未执行）；其他实际服务与 AM／GXM／AV 仍待接 |
| `runtime/gamelib.c`／`gamelib.h` | 游戏码以 `mhgugame.dll`／`.so` 动态库形态 dlopen／LoadLibrary，带 ABI／id 校验 | Vita 32 位小内存下不照搬动态库形态：`src/aot/runtime/gamelib_static.c` 直接绑定 真实 `mhgugame_tables`，校验非 NULL／ABI 1／六个表指针与编译期 `GAMELIB_EXPECTED_ID`，不 dlopen、不建第二套 dispatch；已编入归档并接入 AOT 入口的静态调用链，未设备执行 |
| `tools/gamelib_entry.c` | 编译期静态函数表 | 复用为生成函数接入点：**已与生成 C 一同编入 `libmhgugame.a`**（已归档并静态链接进 production ELF，未设备执行）；**表的外形不是判断执行方式的依据** |
| `runtime/loader.c` | NSO／MOD0 装载：dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS | 维护副本 `src/aot/runtime/loader.c` 用真实 guest 内存与三个 native 视图装载 main／sdk（text→`ro_off`、ro→`data_off`、data→imageEnd，含 gaps／bss／page pad），RW 填充与重定位后关 pin，再按 exact view protect text RX／ro R／data RW；已编入归档，启动库经 `loader_load` 的调用链已静态链接进 AOT ELF，未设备执行。新 `mhgu_aot_protect_view` 只写 guest metadata，不宣称 native USER_RW 变为可执行保护，不支持通用 SVC 子区间 split |
| `runtime/cpu.h`、`runtime/rt.h` | AOT 执行约定：CPU 上下文、`GUEST_BASE 0x10000000000`、`LD*`／`ST*` guest 访存、guest 地址布局 | 属 AOT ABI 而非运行时解码。本项目在 `src/aot/include/{cpu.h,vfp.h,neon_rt.h,gamelib.h,aot_memory.h}` 维护这组头（vfp／neon／gamelib 与基准逐字节一致并保留 MIT，`Cpu` 布局与 4 条 offsetof 断言未动），`src/aot/include/rt.h` 维护副本与本地 CPU 头同目录；SDK-backed backend 落 `src/platform/vita/aot_memory.c` 复用真实 SDK 叶（Sysmem／LibKernel／ThreadMgr／pthread／libgcc），互斥复用既有 `native_mutex`。**已编译进归档；Loader／Kernel／Dispatch 有实现并由 AOT 生产入口经 `rt_boot_start` 静态链接，未设备执行**；Kernel QueryMemory 已从 backed views 派生（含 u64 gap），不再假设 2.5GB heap |
| 基准 runtime kernel／HLE／services | Switch Horizon SVC、nnSDK 服务，以及线程／同步／分派的既有实现 | 维护副本 `src/aot/runtime/kernel.c`／`dispatch.c`、`src/aot/hle/{libc,abort}.c`、`src/aot/runtime/{ipc,simd_int,neon,fs,romfs,time}.c` 已实现 Kernel 内存查询／保护／映射、StaticDispatch、Ticks、native 线程路径、Kernel session、guest libc、IPC transport（`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`）、真实 time provider（RTC64／steady／NetworkTick）与 FS／ROMFS provider、NativeService shared lease（真实 USER_RW、Horizon `MapSharedMemory` 0x13／`UnmapSharedMemory` 0x14）并编入库；`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍非 0 不支持，输入 HLE 已接真实 SceCtrl 采样（30 个原名，当前仅 Npad0 FullKey），原始 HID IPC／共享 ring 与 AM／audio 等未实现，FS 有显式限制，角色索引见 [Switch API 适配](compatibility/README.md) |
| 图形后端（NVN） | Switch 图形接口、shader 编译与显存分配（宿主 shaderc／VMA） | 按 NVN 语义适配原生 GXM，shader 本项目自写 |
| 影片／音频／输入／线程后端 | 影片走宿主 FFmpeg（**基准也未重编译它**）、SDL3 输入、pthread 线程 | 真实音频与音画同步、PSV 真实输入、原生文件与线程 |
| `runtime/platform.h` ＋ `runtime/platform/{windows,linux}.c` | OS 抽象 `plat_*`：reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler | 本项目补 Vita 实现体：本地 `src/aot/include/platform.h` 与 `src/platform/vita/platform_vita.c` 已加入；`plat_*` 只是 OS 抽象，不是唯一后端 |
| `runtime/interp.c` | 可选解释回退（运行期改动代码／cheats、Forge stub） | **Vita 生产必须不链接／关闭**；它是基准可选件，不构成否决基准 AOT |

**未成立的事**：完整移植没有完成。本地生成 C 与 ARM 静态归档**已实际存在并可检查**，CPU 访存桥、SDK-backed backing、真实 NSO loader 与静态 gamelib binder 都已编译进归档。Kernel／Dispatch／VM／native 线程、HLE libc／abort、IPC／SM 核心、真实 time provider、FS／ROMFS provider 与 NativeService shared lease（真实 USER_RW、Horizon 0x13／0x14）源码也已编译进归档，`src/aot/runtime/boot.c` 把 memoryInit／gamelibLoad／loaderLoad／kernelInit／dispatchInit／fsRoots／实际 NPDM／nn::init::Start 串起，并由 AOT 生产入口 `src/platform/vita/aot_main.c` 含一次真实 `rt_boot_start` 调用、静态链接进 production ELF；库与 ELF 都未在设备执行，不等于运行程序；`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍非 0 不支持，时间已接（真 RTC64／steady／NetworkTick，clock／context 由 time provider 填），输入 HLE 已接真实 SceCtrl 采样：保留 30 个原名，当前仅映射端口 0／Npad0 FullKey，其它 style／id 为 0／noSample，无 sensor／actuator handle（消费者 fail closed），键盘 noSample；原始 HID IPC／共享 ring 未注册、ctrl ring 未填，其他服务与 AM／appletOE／GXM／音视频仍未接；production ELF 只做过静态链接核查，未制作 SELF／VPK、未部署、未上机；FS 有 cmd22／临时文件 Commit／journal 递归 Delete/Clean／同 root 并行挂载非 0 等显式限制；归档的 CRT／math 依赖已由当前 ELF 的真实 SDK 链接解析，14 项注入 helper 未出现；ELF 静态核查仍不等于可运行游戏，未映射访问会 fault。已知原版 media subsdk0 只按完整 id 识别、不 map／执行，Native media HLE 未实现；未知 mod／subsdk／NRO 明确拒绝。下一步按实际 SDK 初始化闭合 AM／appletOE、Native GXM 与音视频／media／同步，再由用户实机验收原场景，不造 dummyMain／空成功 stub／假 HID ring／假 TLS／exidx；剩余符号清单见[实际状态](implementation-status.md)链接的报告。基准的 PC／Android 路线已有社区验证，本项目不做其重编译、运行对照或功能夹具；主机上运行原 `gen.py` 只是构建步骤。

## 2. 本项目既有代码的分类（模块级，未逐函数审）

保留 **不等于**已整合、已兼容或已验收；除 `vita_io` 外均**未接生产**。分类只看角色，不按名称建立等价关系。

| 类别 | 模块 | 依据与状态 |
| --- | --- | --- |
| **直接复用基准** | 基准 runtime、`tools/aot/` 维护副本及其生成的 C／静态函数表／入口表 | 主线来源；本项目不重复手写其原函数，也不往 `references/` 写改动 |
| **通用 PSV SDK 叶（可选复用）** | `src/platform/vita/vita_io.[ch]`、`native_mutex.[ch]`、`native_arbiter.[ch]`（vita_io／arbiter 未验收；native_mutex 已被内存桥复用） | 真实 Vita 文件／互斥叶：按新接口核实后复用，不直接搬原有语义 |
| **遗留手写游戏函数：停止再造、保留历史** | `src/recompiled/`：`application`、`application_hooks`、`startup_registry`、`type_registry`、`boot_driver`、`boot_context`、`boot_job`、`job_worker`、`worker_sync`、`worker_dispatch`、`svc_platform` | 采用基准之前的逐函数还原产物，未接生产。新主线采用基准生成的游戏逻辑，不再手工补同类原函数；是否另有目标平台专用部分值得保留，由接口审查决定。`svc_platform` 属旧系统薄封装，不纳入 Switch 系统接口实现 |

**必须避免的误读**：名称相近不等于等价，不按名称建立对应关系；现有手写函数**未逐个审阅**，因此不能声称“已全部判重／全部保留／全部删除”。

## 3. 判断执行方式的纪律

寄存器上下文、guest 地址访问、静态函数表都只是 AOT ABI 的**外形**，不能据此判为解释器；反之，基准里确实存在可选解释器 `interp.c`，须按**实际链接与调用路径**判断。Vita 生产要求：无 JIT、无运行时取指／解码、不链接解释回退。未知强导入必须显式 FATAL 并关闭 borrow，不用 `hle_register(name,NULL)` 的默认 0 假成功；ELF weak 未定义按合法 0 保留。

## 4. 其他参考页

模块级映射见 [模块映射](engine-layer-map.md)；系统接口角色见 [Switch API 适配](compatibility/README.md)；真实盘面见 [实际状态](implementation-status.md)。

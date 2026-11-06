# Vita 开发环境

## 工具与边界

- VitaSDK：`/usr/local/vitasdk`，使用其 `arm-vita-eabi-gcc`、`vita-elf-create`、`vita-make-fself`、`vita-mksfoex`、`vita-pack-vpk`。
- 项目局部真实 newlib 头覆盖：`build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8/`。编译使用显式工具路径，不改全局 SDK，不把宿主 glibc 头带入 ARM 构建。
- 项目局部构建 Python：`build/vita-aot-deps/python-v1`，**只装生成器实际需要的 `lz4`**（参考生成器的 NSO 解压需要）；`capstone`／`unicorn` 等属其他用途，未安装。不改全局 Python／SDK／模型配置，依赖不进 VPK。
- 代码基准：只读的 `references/MHGURecomp`（Switch MHGU 1.4.0 的 32 位 ARM→C），见[复用地图](mhgu-recomp-reuse.md)。其桌面／Android 依赖不能直接当作已具备的 Vita 能力。
- 游戏输入与资源（只读、原件不动）：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`、`references/repacks/switch_pack/modules.json`、资源 `references/repacks/switch_pack/updated/romfs/nativeNX/`。
- GXM 调用与构建方式可参考 `/root/test/WineVita/biko3-vita`；不复制其 shader、GXP、内嵌程序数组或游戏逻辑。
- `/root/test/WineVita/toolchains` 仅作离线工具，不进入 VPK，不扩展其他项目参考。

## 生成与构建入口（已实际执行）

`tools/vita/gen_game.py` 与根 `Makefile` 的 `gen-game`／`vita-game` 调用项目维护的基准副本 `tools/aot/gen.py`（保留 MIT 许可；gen.py 增加显式原指令策略，lifter 保留寄存器对边界修复及 SWP／SWPB 访存桥适配），在 fresh build 目录外置输出全部生成的 C 与静态函数表，并连同基准 `tools/gamelib_entry.c` 编成 `libmhgugame.a`（静态归档，不是 ELF／VPK）。两步均已真实跑通，产物与告警见[状态](implementation-status.md)；主机 Python 只是构建步骤，不是功能验收。

实际编译器组合：`MHGU_CC=/usr/bin/clang`，即 **Clang 23.1.3 作 ARM C 前端**，而目标 ABI、sysroot、头与 `arm-vita-eabi-ar` 全来自 VitaSDK（仍是 Vita 交叉构建，不是 PC 游戏）。VitaSDK 自带 GCC 10 编不了生成 C（上游 `__attribute__((musttail))` return 与 `__builtin_bitreverse32`），未因此改上游代码。

两个 target 都拒绝已存在的输出目录，重跑必须给**新的**目录；当前真实产物是 fresh 生成目录 `build/mhgu-gen/switch-1.4-v10`（policy `original-instructions`）、归档 `build/vita-aot-game/switch-1.4-v19` 与下述 production ELF；V9／V17 及其 `original-instructions-sdk-rel-v1` partial REL 仅作历史保留（字节／SHA／gid 见[状态](implementation-status.md)），旧 v7／v8 生成、v8～v16 归档、更早 v6／v5 与 e3d2b41／memory 批次保留，不要覆盖：

```bash
make gen-game  PYTHON=/root/MHGU-Vita/build/vita-aot-deps/python-v1/bin/python MHGU_GEN_OUT=build/mhgu-gen/new-original-example
make vita-game PYTHON=/root/MHGU-Vita/build/vita-aot-deps/python-v1/bin/python MHGU_GEN_OUT=build/mhgu-gen/new-original-example MHGU_GAME_OUT=build/vita-aot-game/new-original-make-example MHGU_CC=/usr/bin/clang
```

`archive` 直接调用可用 `--jobs 1..4`（默认 1，实际 CLI 写 `--jobs 4`）；`generate` 没有该参数，并行只在 archive 子命令，根 `make -j4` 只并行 make 自身、不等于 4 个 Python worker，根 Makefile 未新增 jobs 变量。示例归档读取同一新生成目录；下面的直接 archive 与上面的 make vita-game 是两种归档方式，各用独立新输出目录：`make gen-game ... MHGU_GEN_OUT=build/mhgu-gen/new-original-example`，archive `--generated build/mhgu-gen/new-original-example --out build/vita-aot-game/new-jobs4-example`；两者均未运行，运行前须确认目录不存在；每次运行仍需全新目录，当前 V19 与既有 V18／V17／V16／V15／V14 均不覆盖：

```bash
/usr/bin/python3 tools/vita/gen_game.py archive --generated build/mhgu-gen/new-original-example --out build/vita-aot-game/new-jobs4-example --vitasdk /usr/local/vitasdk --cc /usr/bin/clang --jobs 4
```

`GEN_CFLAGS` 只增 `-fshort-enums`，生成 C、Native 运行时与入口统一按同一短枚举 ABI 编。`link` 子命令（无 `--jobs`）把单独严格编译的入口对象与 `--whole-archive` 归档、真实 SDK CRT／库链接成 production ELF，只做静态核查：

```bash
/usr/bin/python3 tools/vita/gen_game.py link --archive-dir build/vita-aot-game/switch-1.4-v19 --out build/vita-aot-game/production-native-sm-notregistered-link-v2 --cc /usr/bin/clang --vitasdk /usr/local/vitasdk --newlib-headers build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8
```

上面 `switch-1.4-v19` 是已有归档（只读使用）。未来示例名均未运行、当前不存在：生成 `build/mhgu-gen/switch-1.4-v11`、归档 `build/vita-aot-game/switch-1.4-v20`、链接 `build/vita-aot-game/production-native-sm-notregistered-link-v2`；现有 V10／V19、历史 V18 与各 ELF 不覆盖，运行前先确认 `--out` 不存在。旧 GID 或 Native 源哈希不匹配均在 fresh `--out` 前拒绝，旧 V18 不能用当前源码直接 link；`link-report` 的 `linked` 仅指 linker rc 0，最终符号／区段／map／反汇编另行核查，失败即停不重试。

## GXM 与 shader

SDK 提供 `psp2/gxm.h` 及 GXM stub。参考工程使用 `SceDisplay_stub`、`SceGxm_stub`，通过 shader patcher 注册／创建 vertex、fragment program 并绑定 uniform；本项目编写自己的 shader。

已有离线调用方式是经 `tools/assets/compile_gxp.py` 与 `open-shacccg/tools/oracle` 调用 SceShaccCg。工具部署记录见[原记录](evidence/runtime/shader-environment-confirmation-v1/toolchain-observed-v1.json)，不据此宣称本项目图形已实现。

## 当前接入状态

系统 API 只按 Switch 侧接：Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 对接 VitaSDK，角色索引见 [Switch API 适配](compatibility/README.md)，当前 Loader／静态表绑定、Kernel／Dispatch／VM／native 线程、HLE libc、输入 HLE（保留 30 个原名、真实 SceCtrl 采样、仅 Npad0 FullKey）、IPC／SM 核心（`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`）、真实 time provider（RTC64／steady／NetworkTick）、FS／ROMFS provider 与 NativeService shared lease 已有实现并编入归档；当前 generate 总显式按 `--original-instructions` 生成（Lifter 先解原 word 并在 44 个已知 site 校验，14 项上游扩展 hook 不注入），archive 对 missing／mismatched policy 在 fresh_out 前拒绝；`src/aot/runtime/boot.c` 已在启动库内部先真实调用 `sceAppUtilInit`（OUT param struct 在 privateBootState 持久 memset 0；仅 actual rc 0 记成功，其它 signed raw rc 原样进失败结果；query 新三字段只记本库这次调用，不代表全进程 ready），再调用 memoryInit／gamelibLoad／loaderLoad／kernelInit／dispatchInit／真实 fsRoots／time／input Native init／实际 NPDM／原 nn::init::Start 与两个原 rtld callback；release 无 `sceAppUtilShutdown`、不假清 AppUtil 历史态／params，caller 不得并发 Shutdown／reinit；AOT 生产入口 `src/platform/vita/aot_main.c` 已包含一次真实 `rt_boot_start` 调用并静态链接进 production ELF（ELF 未执行，SDK 初始化仍未在设备执行）；`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍非 0 不支持，原始 HID IPC／共享 ring 未注册、ctrl ring 未填，其他实际服务仍待接入；下一项按实际 SDK 初始化闭合 AM／appletOE、Native GXM 与音视频／media／同步，不造 dummyMain／空成功 stub。`plat_*` 是 OS 抽象接口；图形、音视频和输入还有各自后端，不能只实现 `platform.h` 就称移植完成。基准的 SDL3、Vulkan、shaderc、VMA、FFmpeg、pthread 依赖需按 Vita 能力适配；其 PC／Android 路线已有社区验证，本项目不做重编译或运行对照。

Native 编译统一带 `-D_POSIX_C_SOURCE=200809L -include bits/posix_opt.h`，真实 newlib overlay 用 `-isystem` 保留；strict 源为 memory／loader／gamelib_static／kernel／dispatch／libc／abort／ipc／simd_int／neon／time／fs／romfs／input／boot 共 15，加 `-Wall -Wextra -Werror -femulated-tls`（真实 libgcc emutls，重定位无 `R_ARM_TLS_LE32`），全部严格 Clang ARM 全 0；`native_mutex`／platform 走普通编译。生成函数 `GEN_CFLAGS` 不加 POSIX／bits flag，不用 SDK fake types／`-Wno-*`。LSP 仍缺 sysroot／标准 `sys.executable`；本批 active LSP 2 paths 报 42 条（12 primary＋30 aux），保留不 suppression，不称 lint clean；过去 AppUtil 22／Event 77 仅历史，不当作本批。本批 partial SDK REL `build/vita-aot-game/original-instructions-sdk-rel-v1/game-original-instructions-sdk.rel.o`（身份见[状态](implementation-status.md)）按 actual referenced strong 定义，`sceAppUtilInit` 为真实 strong，原 native event copy 的 `kernel_retain_response_event`／`kernel_allocate_guest_handle_from_held_event`／`kernel_release_response_event`／`ipc_return_native_event` 四项仍为真实 strong；旧并行构建批 jobs4-sdk-rel-v1（已按 V14 重新链接，字节与 V13 REL 相同）只作历史，不作当前身份，`sceKernelGetThreadId`／`sceKernelGetThreadCpuAffinityMask`／`sceKernelChangeThreadCpuAffinityMask`／`sceKernelGetCpuId` 同样解析为真实 strong（仅代码与链接，无 Native 设备执行；亲和子集见[状态](implementation-status.md)），并把 `rt_boot_start`／`rt_boot_query`／`rt_boot_release` 与 `kernel_main_owner_finished`／`kernel_main_owner_release` 五个新导出、NPDM 的 `sceIoOpen`／`sceIoRead`／`sceIoClose` 均解析为真实 strong；同时定义 libpthread API、libgcc emutls、SceKernel、SceRtc、SceAppUtil、实际引用 SceIo（16 项）与 SceCtrl 三项（`sceCtrlSetSamplingMode`／`sceCtrlPeekBufferPositive`／`sceCtrlReadBufferPositive`），Native lease API／Kernel creator／native begin-end 已定义；atomic32 编入 ARM 无未解 atomic-runtime 外部，nativeMemory／Kernel 无 `R_ARM_TLS_LE32`；`hle_*`／neon AES／CRC tables／`rt_parallel`／`rt_sel`／`rt_usad8`／`ipc_*` 保持已定义；真实剩余 CRT／math、registry section roots 与生产 Native 入口仍需闭合；GXM／音频／AM 尚未实现。**不是最终 ELF／VPK**，是可重定位链接检查；事件响应复制和 Native AppUtil 启动前置为前批能力，本批采用原指令生成策略与对应身份校验，AM 服务未注册，尚无生产入口调用启动库、未在设备执行 SDK 初始化或实机进场，设备场景仍 0/5。已知原版 Nintendo media subsdk0 只识别、LOG、不 map／执行，Native media HLE 未实现；未知 id／subsdk1..9／NRO／plugin 明确拒绝，无解释器。

根 `Makefile` 的历史 `vita-runtime` 目标仍走旧解码执行器（`src/app/vita_main.c`），未替换；AOT 线是并列独立的 `src/platform/vita/aot_main.c`＋`gen_game.py link`，只做静态链接核查，见[状态](implementation-status.md)。原始 SDK 环境记录见[原记录](evidence/runtime/requirements-gpu-environment-v1/environment-observed-v1.json)。

资源根保持 `ux0:/data/mhxx/data`，日志保持 `ux0:data/mhxx`（只是目录名）；FS 约定 ROMFS `ux0:/data/mhxx/data/romfs`、save `ux0:/data/mhxx/save`、SD `ux0:/data/mhxx/sdcard` 仅为 API 约定，未部署。程序与资源分开交付，方式见[实机确认](vita-smoke-test.md)；功能验收由用户在实体 PSV 上确认。

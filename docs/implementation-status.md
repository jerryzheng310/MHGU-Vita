# 实际状态

主线是复用 MHGURecomp，将 Switch MHGU 1.4.0 的 AArch32 游戏代码编译为 Vita ARMv7-A，并将 Horizon SVC／nnSDK 接到 VitaSDK。目标与任务见[要求](requirements.md)、[计划](psv-port-plan.md)。

## 当前盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp`，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`；匹配输入在 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源在 `updated/romfs/nativeNX/` |
| 生成器 | 项目维护副本 `tools/aot/`，保留上游 MIT 许可；`gen.py`、`neon.py`、`nso.py` 与基准逐字节一致，`lifter.py` 增加双寄存器越界检查，并把 SWP／SWPB 发射改接访存桥。参考目录未改 |
| 游戏 C | main／sdk 与函数表已实际生成，当前输出 `build/mhgu-gen/switch-1.4-v7/`；生成代码不提交 |
| ARM 游戏码库 | 已实际编译归档（391 对象 = 前 388 ＋ Kernel／Dispatch／platform，全 ARMv7 VFP ABI、零警告），详情见下节；尚未链接为可运行程序 |
| 访存与系统接口 | CPU 的 LD／ST 已按宽度读写，跨 guest 相邻但 native 不连续的区域分片，EXCL／LDA／STL／SWP 按真实对齐 pin 原子；本地 CPU 路径已移除 `GUEST_BASE` 固定偏置，不是截断 identity。raw G2H／H2G 要求调用线程显式 borrow，反查不猜单一 bias，这不等于全部 HLE／gstr／调用方已改好。Loader、`kernel.c`／`dispatch.c` 与 VM／native 线程实现已编入库，但**没有 boot caller** 把 `mhgu_aot_init`、`gamelib_load`、`loader_load`、`kernel_init`、`dispatch_init` 和原版 `nn::init::Start` 串成可运行程序；生产入口仍是旧解码器，未在设备加载任何模块，服务 HLE／IPC 未实现；未映射访问会 fault，Switch API → VitaSDK 只到 SDK 叶 |
| 图形与流程 | GXM、自写 shader、CG 音视频与同步、输入、菜单及后续场景尚未接通 |
| 当前生产构建 | `src/app/vita_main.c` 经 `src/runtime/Makefile` 仍链接旧解码执行器，尚未替换 |
| 遗留手写组件 | `src/recompiled/` 未接生产，停止逐函数扩写；仅按实际接口审查可复用的 PSV SDK 叶 |
| 设备验收 | CG／菜单／选档／建角／村庄均未验收，无可运行游戏 VPK；下一正常节点是原版 CG → 可操作原版菜单，含音频 |

## 本批 Kernel／Dispatch／VM 与原生线程

- Kernel：维护副本保留 upstream copyright／MIT，`references/` 只读。取消独立 `regions[]`＋`plat_commit`，QueryMemory 从 backed views 派生（含 u64 gap），guest `0x28` ABI 不变；`kernel_init` 只校验 Loader 已映射的 6 个 views（每模块 text RX／ro R／data RW），不重复 map 模块；TLS 是真 map，不 eager 占 64MB HLE heap。heap grow 走 append view，shrink／物理保留量分别计账；unmap 已提交 logical bytes 单独记，失败不按错误类别假推进。
- Range／Map：protect split 按实际 native offset／refcount，split 兄弟不误判 alias，真 alias／borrow／revoked 仍保护；MapMemory 建真 alias 而非 copy，源 perm 0 撤权＋unmap 成对核 backing／offset／size 才恢复；不承诺任意跨 view／alias 子区间，明确拒绝不支持项。共享／转移／物理映射尚未接 native lease，相关 SVC 返回非成功（非一律 FATAL），无 fake 对象／handle；HLE／IPC 服务不算已实现。
- 内存信息：GetInfo 5 保留 guest logical heap extent（不是 2.5GB 物理）；6／21 用 actual SDK free user＋owned physical，7／22 计 actual physical owned（含 pending）；不从 AOT archive 大小推 RAM，不编 GPU／AV 预留；未来真实资源先初始化再给 game sizing；超过实际分配能力的请求失败，不做 silent clamp。Native 设备内存查询尚未实际执行（代码／链接路径已有），不能称 PSV 容量测量通过。
- 线程／同步：原等待／交接、mutex／condvar／arbiter 算法改用 checked native atomic／currentThread TLS；native pthread 是 SDK 对象，Guest handles 独立不当 SceUID。线程 1MiB 是命名软件栈策略，不是硬件容量事实；create 前设真实 `PTHREAD_CREATE_DETACHED`，TLS 2048 bitmap，constructing 持有防未发布回收，Start／Close／Get／Set／GetId 锁内；仅无 handles 且已退出／未 start 且无 wait／self 使用才在 cond_destroy 成功后 free＋TLS 回收；destroy 失败 tracked pending 后续重试，不能说所有错误资源立即释放或设备线程已验收。
- Dispatch：真实 tables／排序／call，`rt_dispatch`／`rt_svc`／`rt_ticks`／`rt_udf`、`guest_call`、`g_fnprof`／`g_fnhook` 及相关函数导出已定义；未知未绑定 HLE／guest 入口 fail closed，不 0 返回，解释器／Forge 不启用。Ticks 用 exact u64 整数式实现 19.2MHz，不需 ARM32 不支持的 int128，语义未删。服务 HLE 仍无实现，section registry 空 anchor 不是可用服务。
- 启动边界：没有新 boot caller 把 `mhgu_aot_init`／静态 gamelib／loader／kernel／dispatch／`nn::init::Start` 完整串进可运行程序，生产旧 `src/app/vita_main.c` 仍是 decoder。HLE actual 函数、IPC service 真实对象注册、GXM 自写 shader、CG 视频音频输入菜单未接；强 imports 可能因未实现 HLE 真实 FATAL，是正确 fail closed，不能报告原版 boot 已通。

## 当前编译产物

- 归档：`build/vita-aot-game/switch-1.4-v6/libmhgugame.a`，164,184,066 字节，SHA-256 `52d69ba50a74e01f3cbfe2be5dd2b0538ef9a231da524231b612792b3feed36c`，gamelib id `5d6599ea83d9dc1f`；生成输入为 `build/mhgu-gen/switch-1.4-v7`。旧 loader／memory 批次与产物保留，不覆盖、不改判。
- 391 个对象全部为 ELF32／ARMv7，VFP 寄存器参数 ABI；Clang ARM 前端配合 VitaSDK sysroot／头／archiver，保留 `musttail`、`bitreverse`、`Cpu` 布局与原静态断言，编译警告 0；前置四 core 严格 Clang ARM 全 0，无 game／device 执行。strict 源为 memory／loader／gamelib_static／kernel／dispatch，加 `-Wall -Wextra -Werror -femulated-tls`；`native_mutex`／platform 走普通编译。所有 Native TU 带 `-D_POSIX_C_SOURCE=200809L -include bits/posix_opt.h`，真实 newlib overlay `-isystem` 保留；生成函数 `GEN_CFLAGS` 不加 POSIX／bits flag，也不用 SDK fake types／`-Wno-*`。地址表、函数表、数量及 `mhgugame_tables`、`main_fn_*`／`sdk_fn_*`、`mhgu_aot_*`、`gamelib_load`、`loader_*`、`kernel_*`、`dispatch_init` 等导出已定义；根 `Makefile` 的 `gen-game`／`vita-game` 与 `tools/vita/gen_game.py` 把 `src/aot` 原生源与本地头编进同一归档，id hash 取实际 `tools/aot` 与本地头。vfp／neon／gamelib 三头与基准逐字节一致，MIT 随 `src/aot/LICENSE`。
- Loader：`src/aot/runtime/loader.c` 是从基准移植的真实 NSO／MOD0 装载器，走本轮 guest 内存桥与真实 `sceKernelAllocMemBlock`；实现 dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS，按与原 `kernel_init` 相同的三个 native 视图装载 main／sdk（text→`ro_off`、ro→`data_off`、data→imageEnd，含 gaps／bss／page pad），RW 填充＋重定位，关 pin 后按 exact view protect text RX／ro R／data RW。新增 `mhgu_aot_protect_view` 只写 guest metadata，**不宣称 native USER_RW 变成可执行保护**；SVC range protect 的 split 已由 Kernel 按 native offset／refcount 实现，不支持项显式拒绝。两模块均按完整 32 字节 BuildID 校验；模块持久字段为 guest u32；sym／str／LZ4 的 borrow 只在当前线程范围内使用并关闭，`loader_symbol_at` 复制到 caller buffer，不返回已关闭的 native guest 字符串；不引入 4GB `GUEST_BASE`，不在 `plat_commit` 静默吞错。
- 静态表绑定：`src/aot/runtime/gamelib_static.c` 直接绑定真实 `mhgugame_tables`，校验非 NULL／`GAMELIB_ABI` 1／六个表指针／编译期同 gid 的 `GAMELIB_EXPECTED_ID` 字符串；不 dlopen、不建第二套 dispatch。
- 已知原版 subsdk0 **不是 mod**：它是 Nintendo nnMedia／OMX 媒体库（实际文件按完整 32 字节校验匹配）；基准 loader 原就不加载游戏自带 subsdk、只给 mod 算 layout，媒体走 HLE。本 Loader 显式识别该已知原版 id 并 LOG，不 map／执行；**Native media HLE 仍待实现**。未知 id／subsdk1..9／NRO／plugin 本批明确拒绝，无解释器。识别此文件不代表媒体功能已接通。
- 契约纠错：未解析的**强**导入显式 FATAL 并关闭 borrow，不用 `hle_register(name,NULL)` 默认返回 0 假成功；ELF weak 未定义合法 0 保持。独立 review 已修 LZ4 边界／checked length／off0／overlap copy。
- 访存后端 `src/platform/vita/aot_memory.c` 用真实 `sceKernelAllocMemBlock(USER_RW)`／`GetBase`／`Free`／`GetFreeMemorySize`（`info.size` 真填）：每 region 一个稳定 owned block，alias 共享同一 backing 并计数，borrow pin 防 free；同步复用既有 `native_mutex` 的真实 SceLwMutex，native 错误原样保留、不 fake 成 Switch 结果，不虚构 2.5GB。**只有源码与链接已核，未在设备执行任何分配**，不能称硬件分配已通过或性能可玩。
- TLS：按 manifest，所有 Native TU 统一 `-D_POSIX_C_SOURCE=200809L -include bits/posix_opt.h`，Kernel／Dispatch／memory 等指定 strict 源加 `-Wall -Wextra -Werror -femulated-tls`（真实 libgcc emutls，重定位无 `R_ARM_TLS_LE32`）；生成函数 `GEN_CFLAGS` 不加 POSIX／bits flag。未造 TLS／exidx／global thread token 替代；归档字节数不等于运行内存，也不代表设备容量验收。
- partial SDK REL：`build/vita-aot-game/kernel-sdk-rel-v1/game-kernel-sdk.rel.o` 链接 installed SDK 与真实 libpthread；libpthread 实际引用 API、libgcc emutls 及 SceKernel（含 4 个 sysmem）均 real strong 定义，SDK 检查按 actual referenced 判定。剩余真实外部含 `neon_*`／`rt_parallel`／`rt_sel`／`rt_usad8`、HLE／IPC／services／CRT／math 等，清单在 report；这是可重定位链接检查，不是设备执行，**不是最终 ELF／VPK**。
- 扣除库内定义后归档仍有外部符号（runtime／HLE／NEON／hook／数学／配置及 Sysmem／LwMutex 入口），清单见 artifact-report，不在文档复述。静态归档不等于最终链接或系统接口已实现。
- 本批证据：[前端编译](evidence/static-native/engine-entry-chain-v1/aot-kernel-front-compile-v4/)、[生成](evidence/static-native/engine-entry-chain-v1/aot-kernel-generate-v1/)、[ARM 归档](evidence/static-native/engine-entry-chain-v1/aot-kernel-arm-archive-v1/)、[SDK 产物报告](evidence/static-native/engine-entry-chain-v1/aot-kernel-sdk-artifacts-v2/artifact-report.json)。旧 `aot-loader-*`／memory 批次证据保留，不覆盖、不改判。

## 通用发射修复

`extra_ldst` 的 LDRD／STRD 分支在 `rt == 15` 时会引用不存在的第二个寄存器。项目副本在发射访存前走现有 `Unsupported` → `rt_udf` 路径，不扩寄存器数组、不屏蔽告警、不逐函数替换。

新生成产物中有三处对应的错误收口；全量 ARM 编译日志为零告警，原两条越界告警已消失。这只解决明确的 `r16` 发射越界，不声称所有字面量池、noreturn 边界或 ARM 指令合法性均已处理。

**下一项**：直接复用 HLE／libc 与 IPC 注册、真实服务域，并接启动链——新 boot caller 连接 `mhgu_aot_init`、静态表、Loader、Kernel、Dispatch，再进入原版 `nn::init::Start`；不手写 game 函数、不先包旧 Main 停点。Kernel／Dispatch 源码适配已实现并编入库，但 Boot 尚未调用；服务 HLE／IPC 真实对象注册、GXM 自写 shader、CG／音频／输入／菜单仍未接。guest 内存容量按实际预算返回。

原始结果：`evidence/static-native/engine-entry-chain-v1/aot-memory-generate-v1/`、`aot-memory-arm-archive-v1/`、`aot-memory-sdk-artifacts-v1/artifact-report.json`、`aot-memory-final-review-record-v1/`、`aot-memory-final-code-freeze-v1/`；上一轮 `aot-lifter-port-*` 与旧产物保留，不改判。

资源根保持 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`；程序 VPK 与资源分开。开发侧只审查代码与 Vita 编译产物，不做 PC／Android 游戏对照或功能夹具；功能由用户上机确认。环境与构建命令见[环境](vita-environment.md)。

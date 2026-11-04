# 实际状态

主线是复用 MHGURecomp，将 Switch MHGU 1.4.0 的 AArch32 游戏代码编译为 Vita ARMv7-A，并将 Horizon SVC／nnSDK 接到 VitaSDK。目标与任务见[要求](requirements.md)、[计划](psv-port-plan.md)。

## 当前盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp`，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`；匹配输入在 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源在 `updated/romfs/nativeNX/` |
| 生成器 | 项目维护副本 `tools/aot/`，保留上游 MIT 许可；`gen.py`、`neon.py`、`nso.py` 与基准逐字节一致，`lifter.py` 增加双寄存器越界检查，并把 SWP／SWPB 发射改接访存桥。参考目录未改 |
| 游戏 C | main／sdk 与函数表已实际生成，当前输出 `build/mhgu-gen/switch-1.4-v6/`；生成代码不提交 |
| ARM 游戏码库 | 已实际编译归档（388 对象 = 原 386 ＋ Loader ＋ staticBinder，全 ARMv7 VFP ABI、零警告），详情见下节；尚未链接为可运行程序 |
| 访存与系统接口 | CPU 的 LD／ST 已按宽度读写，跨 guest 相邻但 native 不连续的区域分片，EXCL／LDA／STL／SWP 按真实对齐 pin 原子；本地 CPU 路径已移除 `GUEST_BASE` 固定偏置，不是截断 identity。raw G2H／H2G 要求调用线程显式 borrow，反查不猜单一 bias，这不等于全部 HLE／gstr／调用方已改好。Loader `src/aot/runtime/loader.c` 与 `gamelib_static.c` 已有实现并编入库，但**没有启动调用方** 连接 `mhgu_aot_init`、`gamelib_load`、`loader_load`、`kernel_init`、`dispatch_init` 和原版 `nn::init::Start`，生产入口仍是旧解码器，未在设备加载任何模块；未映射访问会 fault，Switch API → VitaSDK 只到 SDK 叶 |
| 图形与流程 | GXM、自写 shader、CG 音视频与同步、输入、菜单及后续场景尚未接通 |
| 当前生产构建 | `src/app/vita_main.c` 经 `src/runtime/Makefile` 仍链接旧解码执行器，尚未替换 |
| 遗留手写组件 | `src/recompiled/` 未接生产，停止逐函数扩写；仅按实际接口审查可复用的 PSV SDK 叶 |
| 设备验收 | CG／菜单／选档／建角／村庄均未验收，无可运行游戏 VPK；下一正常节点是原版 CG → 可操作原版菜单，含音频 |

## 当前编译产物

- 归档：`build/vita-aot-game/switch-1.4-v5/libmhgugame.a`，164,140,274 字节，SHA-256 `62ed6d12c84944d2e64369abcf28acf4d7558531756cd77f5e25341d6aec4ba9`，gamelib id `474acfcee73a843b`；生成输入为 `build/mhgu-gen/switch-1.4-v6`。旧 memory 批次（e3d2b41）的生成与库保留，不覆盖。
- 388 个对象全部为 ELF32／ARMv7，VFP 寄存器参数 ABI；Clang ARM 前端配合 VitaSDK sysroot／头／archiver，保留 `musttail`、`bitreverse` 与原静态断言，编译警告 0。`src/platform/vita/aot_memory.c`、`src/aot/runtime/loader.c`、`gamelib_static.c` 三个 native 源在归档前以 `-Wall -Wextra -Werror` 前置编译为 0，含标准 `errno.h`，没有为 LSP 缺链删源码。地址表、函数表、数量及 `mhgugame_tables`、`main_fn_*`／`sdk_fn_*`、`mhgu_aot_protect_view`、`gamelib_load`、`loader_load`、`loader_find_symbol`、`loader_module_symbol`、`loader_symbol_at` 等导出已定义；根 `Makefile` 的 `gen-game`／`vita-game` 与 `tools/vita/gen_game.py` 把 `src/aot` 原生源与本地头编进同一归档，id hash 取实际 `tools/aot` 与本地头。vfp／neon／gamelib 三头与基准逐字节一致，MIT 随 `src/aot/LICENSE`。
- Loader：`src/aot/runtime/loader.c` 是从基准移植的真实 NSO／MOD0 装载器，走本轮 guest 内存桥与真实 `sceKernelAllocMemBlock`；实现 dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS，按与原 `kernel_init` 相同的三个 native 视图装载 main／sdk（text→`ro_off`、ro→`data_off`、data→imageEnd，含 gaps／bss／page pad），RW 填充＋重定位，关 pin 后按 exact view protect text RX／ro R／data RW。新增 `mhgu_aot_protect_view` 只写 guest metadata，**不宣称 native USER_RW 变成可执行保护**，不支持通用 SVC 子区间 split。两模块均按完整 32 字节 BuildID 校验；模块持久字段为 guest u32；sym／str／LZ4 的 borrow 只在当前线程范围内使用并关闭，`loader_symbol_at` 复制到 caller buffer，不返回已关闭的 native guest 字符串；不引入 4GB `GUEST_BASE`，不在 `plat_commit` 静默吞错。
- 静态表绑定：`src/aot/runtime/gamelib_static.c` 直接绑定真实 `mhgugame_tables`，校验非 NULL／`GAMELIB_ABI` 1／六个表指针／编译期同 gid 的 `GAMELIB_EXPECTED_ID` 字符串；不 dlopen、不建第二套 dispatch。
- 已知原版 subsdk0 **不是 mod**：它是 Nintendo nnMedia／OMX 媒体库（实际文件按完整 32 字节校验匹配）；基准 loader 原就不加载游戏自带 subsdk、只给 mod 算 layout，媒体走 HLE。本 Loader 显式识别该已知原版 id 并 LOG，不 map／执行；**Native media HLE 仍待实现**。未知 id／subsdk1..9／NRO／plugin 本批明确拒绝，无解释器。识别此文件不代表媒体功能已接通。
- 契约纠错：未解析的**强**导入显式 FATAL 并关闭 borrow，不用 `hle_register(name,NULL)` 默认返回 0 假成功；ELF weak 未定义合法 0 保持。独立 review 已修 LZ4 边界／checked length／off0／overlap copy。
- 访存后端 `src/platform/vita/aot_memory.c` 用真实 `sceKernelAllocMemBlock(USER_RW)`／`GetBase`／`Free`／`GetFreeMemorySize`（`info.size` 真填）：每 region 一个稳定 owned block，alias 共享同一 backing 并计数，borrow pin 防 free；同步复用既有 `native_mutex` 的真实 SceLwMutex，native 错误原样保留、不 fake 成 Switch 结果，不虚构 2.5GB。**只有源码与链接已核，未在设备执行任何分配**，不能称硬件分配已通过或性能可玩。
- TLS：仅 `aot_memory.c` 的 NATIVE 编译加 `-femulated-tls`（真实 libgcc emutls，重定位无 `R_ARM_TLS_LE32`），未造 TLS／exidx／global thread token 替代；归档字节数不等于运行内存，也不代表设备容量验收。
- partial SDK REL：`build/vita-aot-game/loader-sdk-rel-v1/game-loader-sdk.rel.o` 链接 installed SDK 的 Sysmem／LibKernel／ThreadMgr stub、libgcc 与真实 libpthread；`__emutls_get_address`、8 个 pthread 与 4 个 Sysmem 叶已 real strong 解析，loader／staticBinder／protect 符号真实 defined；未造 TLS 或 SDK 占位。剩余真实 HLE／runtime／CRT／math／dispatch／kernel 未闭合（清单在报告），**不是最终 ELF／VPK**，更不是设备成功。
- 扣除库内定义后归档仍有外部符号（runtime／HLE／NEON／hook／数学／配置及 Sysmem／LwMutex 入口），清单见 artifact-report，不在文档复述。静态归档不等于最终链接或系统接口已实现。
- 本批证据：[前端编译](evidence/static-native/engine-entry-chain-v1/aot-loader-front-compile-v2/)、[生成](evidence/static-native/engine-entry-chain-v1/aot-loader-generate-v1/)、[ARM 归档](evidence/static-native/engine-entry-chain-v1/aot-loader-arm-archive-v1/)、[SDK 产物报告](evidence/static-native/engine-entry-chain-v1/aot-loader-sdk-artifacts-v1/artifact-report.json)。旧 memory 批次证据保留。

## 通用发射修复

`extra_ldst` 的 LDRD／STRD 分支在 `rt == 15` 时会引用不存在的第二个寄存器。项目副本在发射访存前走现有 `Unsupported` → `rt_udf` 路径，不扩寄存器数组、不屏蔽告警、不逐函数替换。

新生成产物中有三处对应的错误收口；全量 ARM 编译日志为零告警，原两条越界告警已消失。这只解决明确的 `r16` 发射越界，不声称所有字面量池、noreturn 边界或 ARM 指令合法性均已处理。

**下一项**不再是手写 gamefn，而是复用 Kernel／Dispatch／HLE，接真正的静态启动入口：新启动链须连接 `mhgu_aot_init`、静态表、Loader、Kernel、Dispatch，再进入原版 `nn::init::Start`。Kernel 内存表、真实堆预算与扩展、TLS、线程和 IPC 仍待移植；Loader 有实现不等于 Kernel 完成。guest 内存容量须按实际预算返回；保留生成的原游戏函数，不回到逐函数重写或旧 main 停点包。

原始结果：`evidence/static-native/engine-entry-chain-v1/aot-memory-generate-v1/`、`aot-memory-arm-archive-v1/`、`aot-memory-sdk-artifacts-v1/artifact-report.json`、`aot-memory-final-review-record-v1/`、`aot-memory-final-code-freeze-v1/`；上一轮 `aot-lifter-port-*` 与旧产物保留，不改判。

资源根保持 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`；程序 VPK 与资源分开。开发侧只审查代码与 Vita 编译产物，不做 PC／Android 游戏对照或功能夹具；功能由用户上机确认。环境与构建命令见[环境](vita-environment.md)。

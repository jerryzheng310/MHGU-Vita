# 实际状态

主线是复用 MHGURecomp，将 Switch MHGU 1.4.0 的 AArch32 游戏代码编译为 Vita ARMv7-A，并将 Horizon SVC／nnSDK 接到 VitaSDK。目标与任务见[要求](requirements.md)、[计划](psv-port-plan.md)。

## 当前盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp`，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`；匹配输入在 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源在 `updated/romfs/nativeNX/` |
| 生成器 | 项目维护副本 `tools/aot/`，保留上游 MIT 许可；`gen.py`、`neon.py`、`nso.py` 与基准逐字节一致，`lifter.py` 增加双寄存器越界检查，并把 SWP／SWPB 发射改接访存桥。参考目录未改 |
| 游戏 C | main／sdk 与函数表已实际生成，当前输出 `build/mhgu-gen/switch-1.4-v5/`；生成代码不提交 |
| ARM 游戏码库 | 已实际编译归档（386 对象，含原生访存后端与互斥），详情见下节；尚未链接为可运行程序 |
| 访存与系统接口 | CPU 的 LD／ST 已按宽度读写，跨 guest 相邻但 native 不连续的区域分片，EXCL／LDA／STL／SWP 按真实对齐 pin 原子；本地 CPU 路径已移除 `GUEST_BASE` 固定偏置，不是截断 identity。raw G2H／H2G 要求调用线程显式 borrow，反查不猜单一 bias，这不等于全部 HLE／gstr／Loader 调用方已改好。**Loader／Kernel 的执行期 map 调用与静态入口仍未接**，未映射访问会 fault；Switch API → VitaSDK 只到 SDK 叶 |
| 图形与流程 | GXM、自写 shader、CG 音视频与同步、输入、菜单及后续场景尚未接通 |
| 当前生产构建 | `src/app/vita_main.c` 经 `src/runtime/Makefile` 仍链接旧解码执行器，尚未替换 |
| 遗留手写组件 | `src/recompiled/` 未接生产，停止逐函数扩写；仅按实际接口审查可复用的 PSV SDK 叶 |
| 设备验收 | CG／菜单／选档／建角／村庄均未验收，无可运行游戏 VPK；下一正常节点是原版 CG → 可操作原版菜单，含音频 |

## 当前编译产物

- 归档：`build/vita-aot-game/switch-1.4-v4/libmhgugame.a`，164,121,700 字节，SHA-256 `83f966c115264abcf42e32061c26d4633eb19c6ca60cbda1ef230eaa73842d7c`，gamelib id `018195fe494d0f0f`；生成输入为 `build/mhgu-gen/switch-1.4-v5`。
- 386 个对象全部为 ELF32／ARMv7，VFP 寄存器参数 ABI；Clang 23 ARM 前端配合 VitaSDK sysroot／头／archiver，保留 `musttail`、`bitreverse` 与原静态断言，编译警告 0。地址表、函数表、数量及 `mhgugame_tables` 等导出已定义；根 `Makefile` 的 `gen-game`／`vita-game` 与 `tools/vita/gen_game.py` 把 `src/aot` 原生源与本地头编进同一归档，id hash 取实际 `tools/aot` 与本地头。vfp／neon／gamelib 三头与基准逐字节一致，MIT 随 `src/aot/LICENSE`。
- 访存后端 `src/platform/vita/aot_memory.c` 用真实 `sceKernelAllocMemBlock(USER_RW)`／`GetBase`／`Free`／`GetFreeMemorySize`（`info.size` 真填）：每 region 一个稳定 owned block，alias 共享同一 backing 并计数，borrow pin 防 free；同步复用既有 `native_mutex` 的真实 SceLwMutex，native 错误原样保留、不 fake 成 Switch 结果，不虚构 2.5GB。**只有源码与链接已核，未在设备执行任何分配**，不能称硬件分配已通过或性能可玩。
- TLS：仅 `aot_memory.c` 的 NATIVE 编译加 `-femulated-tls`（真实 libgcc emutls，重定位无 `R_ARM_TLS_LE32`），未造 TLS／exidx／global thread token 替代；归档字节数不等于运行内存，SDK 静态段 text 118,105,962／data 32／bss 68,616 只是产物段统计，不是设备可分配量或容量验收。
- partial SDK REL：`build/vita-aot-game/memory-sdk-rel-v1/game-memory-sdk.rel.o` 链接 installed SDK 的 Sysmem／LibKernel／ThreadMgr stub、libgcc 与真实 libpthread；4 个 sysmem 函数、`__emutls_get_address` 与 8 个 pthread 已是 real strong 定义，剩余 runtime／HLE／数学／CRT 未闭合（实际清单在报告）。**不是最终 ELF／VPK**。
- 扣除库内定义后归档仍有外部符号（runtime／HLE／NEON／hook／数学／配置及 Sysmem／LwMutex 入口），清单见 artifact-report，不在文档复述。静态归档不等于最终链接或系统接口已实现。

## 通用发射修复

`extra_ldst` 的 LDRD／STRD 分支在 `rt == 15` 时会引用不存在的第二个寄存器。项目副本在发射访存前走现有 `Unsupported` → `rt_udf` 路径，不扩寄存器数组、不屏蔽告警、不逐函数替换。

新生成产物中有三处对应的错误收口；全量 ARM 编译日志为零告警，原两条越界告警已消失。这只解决明确的 `r16` 发射越界，不声称所有字面量池、noreturn 边界或 ARM 指令合法性均已处理。

**下一项**是接入基准 Loader／Kernel 的实际初始化与 region／heap／map 调用，迁移运行时的借用指针调用，再连接静态游戏表和原版启动入口。guest 内存容量须按实际预算返回；保留生成的原游戏函数，不回到逐函数重写。

原始结果：`evidence/static-native/engine-entry-chain-v1/aot-memory-generate-v1/`、`aot-memory-arm-archive-v1/`、`aot-memory-sdk-artifacts-v1/artifact-report.json`、`aot-memory-final-review-record-v1/`、`aot-memory-final-code-freeze-v1/`；上一轮 `aot-lifter-port-*` 与旧产物保留，不改判。

资源根保持 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`；程序 VPK 与资源分开。开发侧只审查代码与 Vita 编译产物，不做 PC／Android 游戏对照或功能夹具；功能由用户上机确认。环境与构建命令见[环境](vita-environment.md)。

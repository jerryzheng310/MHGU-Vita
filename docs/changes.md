# 变动记录

## 当前方向

- 以只读的 `references/MHGURecomp` 为基准，直接复用 AOT 生成器、runtime 与游戏代码，系统 API 统一按 Switch MHGU 1.4.0 的 Horizon SVC／nnSDK 接到 VitaSDK；图形按 NVN 语义适配 GXM。
- 开发侧做代码审查、Vita 交叉编译和产物检查；功能由用户上机确认，不做 PC／Android 游戏对照或新增功能测试基座。

## 已完成的构建接入

`gen-game`／`vita-game` 已生成 main／sdk C 与 ARM 静态库；Clang ARM 前端保留上游 `musttail` 和 `bitreverse`，SDK 提供目标 ABI、sysroot、头与 archiver。必要的 `lz4` 只安装在项目局部环境。产物不是可运行 VPK。

## 本批生成器维护

将基准四个 AOT 工具及 MIT 许可复制到 `tools/aot/`，其中三个工具保持逐字节一致，仅在 `lifter.py` 增加 LDRD／STRD 第二寄存器越界检查。构建入口及源码身份哈希改为使用实际维护的副本；参考目录未改。

重新生成并全量 ARM 编译后，原越界告警已消失，编译日志零告警。当前静态库及未接入边界见[状态](implementation-status.md)，后续任务见[计划](psv-port-plan.md)。不据此声明游戏或全部指令语义已验收。

## 本批：AOT 访存桥与 SDK 叶

- 新增 `src/aot/include/{cpu.h,vfp.h,neon_rt.h,gamelib.h,aot_memory.h}` 与 `src/aot/LICENSE`／`README`；vfp／neon／gamelib 保持与基准逐字节一致，`Cpu` 布局与 offsetof 断言未改。
- CPU 的 LD／ST 改为按宽度读写并分片，EXCL／LDA／STL／SWP 按真实对齐 pin 原子；本地 CPU 路径已移除 `GUEST_BASE` 固定偏置。原生后端 `src/platform/vita/aot_memory.c` 用真实 `sceKernelAllocMemBlock` 等 SDK 叶，互斥复用 `native_mutex`。归档 386 对象、零警告。
- 已做 partial SDK REL（Sysmem／emutls／pthread 叶），并修掉若干后端确定缺陷（raw 保留）。**未最终链接、Loader／Kernel map 与静态入口未接、未上机**，产物与边界见[状态](implementation-status.md)。

## 本批：Loader 与静态表绑定

- 新增 `src/aot/runtime/loader.c`（真实 NSO／MOD0、dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS；main／sdk 三视图映射、RW 填充与重定位、关 pin 后 exact-view protect text RX／ro R／data RW）与 `src/aot/runtime/gamelib_static.c`（realm `hgugame_tables`、ABI 1、六表指针、编译期 gid 校验，无 dlopen、无第二套 dispatch）；`rt.h` 维护副本与本地 CPU 同目录。
- 已知原版 Nintendo media subsdk0 按完整 32 字节 id 识别但只记录、不 map／执行，Native media HLE 仍待实现；未知 id／subsdk1..9／NRO／plugin 明确拒绝，无解释器；未知强导入显式失败而非假成功。
- 新归档 `build/vita-aot-game/switch-1.4-v5/libmhgugame.a`（388 对象、零警告）与真实 partial SDK REL `loader-sdk-rel-v1/game-loader-sdk.rel.o` 已产出；**生产启动链仍未接**：没有 boot caller 调用 Loader／Kernel／Dispatch，Kernel 内存表／预算／TLS／线程／IPC 仍待 port。完整产物身份见[状态](implementation-status.md)。
- `tools/vita/gen_game.py` 仅修正清单 `note` 人读文字；编译输入、id、metadata 哈希逻辑不变，旧 archive 的 raw 记录保留。

## 本批：Kernel／Dispatch／VM 与原生线程

- 维护副本新增 `src/aot/runtime/kernel.c`／`dispatch.c`、本地 `src/aot/include/kernel.h`／`platform.h` 与 `src/platform/vita/platform_vita.c`，并扩展既有 guest 内存／native 线程实现；upstream copyright／MIT 保留，`references/` 只读，同组 local CPU 头保持、不混 `GUEST_BASE` 高基址。Kernel QueryMemory 从 backed views 派生（含 u64 gap），`kernel_init` 只校验 Loader 已映射的 6 views；heap grow／shrink／unmap／physical 保留分别计账；protect split 按 native offset／refcount，MapMemory 建真 alias、不支持项显式拒绝；共享／转移／物理映射未接 native lease 时 SVC 返回非成功，无 fake handle。
- 线程改用 checked native atomic／currentThread TLS，native pthread 对象与 Guest handles 分离；1MiB 只是命名软件栈策略，TLS 2048 bitmap，create 前 `PTHREAD_CREATE_DETACHED`，仅安全回收后 free＋TLS；destroy 失败 tracked pending 重试。Dispatch 真实 tables／排序／call、`rt_dispatch`／`rt_svc`／`rt_ticks`／`rt_udf`／`guest_call` 与 profile／hook 导出已定义，未知入口 fail closed；Ticks 用 exact u64 19.2MHz 式，无 int128。服务 HLE／IPC 仍无实现。
- 新归档 `build/vita-aot-game/switch-1.4-v6/libmhgugame.a`（391 对象、零警告）与 `kernel-sdk-rel-v1/game-kernel-sdk.rel.o` 已产出；**没有 boot caller** 串 `mhgu_aot_init`／静态表／Loader／Kernel／Dispatch／`nn::init::Start`，生产入口仍是旧 decoder。产物身份与证据见[状态](implementation-status.md)，旧批次保留不改判。

## 历史

旧变动、失败、告警与设备记录保留在原始 `evidence/`、构建目录、实际文档备份与 Git 历史中，不再复制到当前任务表。源码、游戏输入、参考工程和资源原件未清理。

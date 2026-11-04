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

## 历史

旧变动、失败、告警与设备记录保留在原始 `evidence/`、构建目录、实际文档备份与 Git 历史中，不再复制到当前任务表。源码、游戏输入、参考工程和资源原件未清理。

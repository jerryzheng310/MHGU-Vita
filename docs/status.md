# 实际状态

本页只写当前盘面：有什么、缺什么、哪些没验收。目标见[要求](requirements.md)，队列见[计划](plan.md)。

## 1. 盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp` `c25f1c88…`；输入 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源 `updated/romfs/nativeNX/` |
| 生成器 | 维护副本 `tools/aot/`（MIT 保留）；`gen.py` 增 `--original-instructions`（默认关，generate 总显式传），`lifter.py` 增双寄存器越界检查，neon／nso 与基准逐字节一致；`references/` 未改 |
| 生成 C | `build/mhgu-gen/switch-1.4-v10/`，gamelib id `7a0d2ff5f685605a`，383 个生成 C；生成物不提交 |
| ARM 归档 | `build/vita-aot-game/switch-1.4-v100/libmhgugame.a`，164,825,674 B，SHA-256 `520dc882…`，414 对象，零警告，gid 同上 |
| 生产 ELF | `build/vita-aot-game/production-native-v100/mhgugame-native.elf`，162,219,148 B（含 2.09 MB 场景包），SHA-256 `3e7b2f43…`；入口单独严格 TU 编译 rc 0、真实 SDK 链接 rc 0 |
| 诊断 VPK | `build/vita-vpk/experimental-v75/MHGU-Scene38.vpk`，77,146,522 B，SHA-256 `ab4982ab…`，TITLE_ID `MHGU00071`（覆盖安装），stamp `aot diagnostic-v38`；场景包随 eboot 进 VPK |
| 当前入口 | `src/platform/vita/aot_main.c` 的 `main` 调 `gxm_scene_show()`：怪物站在地图地表，原始 BC3／BC1 字节作 UBC3／UBC1 纹理，带深度绘制；右摇杆（ANALOG 模式）环绕相机，不自动退出 |
| 旧解码线 | 根 `Makefile` 的 `vita-runtime` → `src/runtime/Makefile` → `src/app/vita_main.c`＋`src/compat/3ds/`，仍是 PC 解码执行原指令流的旧底座，不是本路线 |
| 设备验收 | **0/5 场景**（CG／菜单／选档／建角／村庄）；没有可运行的游戏 VPK |

## 2. 已实现并编入归档（按层）

| 层 | 内容 |
| --- | --- |
| 访存与内存 | `aot_memory.c` 用真实 `sceKernelAllocMemBlock(USER_RW)`，每 region 一个 owned block；alias 共享 backing，borrow pin 防 free；LD／ST 按宽度读写并在 native 不连续处分片；EXCL／LDA／STL／SWP 按真实对齐 pin |
| 装载 | `loader.c` 真实 NSO／MOD0（dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS、main／sdk 三视图、exact-view protect）；`gamelib_static.c` 直接绑定 `mhgugame_tables`（ABI 1＋编译期 gid 校验，不 dlopen） |
| Kernel／Dispatch | `kernel.c`：QueryMemory 从 backed views 派生、heap grow／shrink 计账、protect split、MapMemory alias、TLS、native pthread 线程、SVC 0x13／0x14 共享映射；`dispatch.c`：真实表、排序、`rt_dispatch`／`rt_svc`／`rt_ticks`，未知入口 fail closed |
| IPC／服务 | `ipc.c` transport＋`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`；`fs.c` 用真实 `sceIo*`（Pread／Pwrite／SetSize／Flush／Devctl），存档 journal；`time.c` 真 RTC64／steady／NetworkTick；`input.c` 30 个原 `nn::hid` 名接真实 `sceCtrl`（仅 Npad0 FullKey） |
| HLE | `libc.c`（memcpy／str*／AEABI div／ARG64，跨 view 读写）、`abort.c`（真实 native abort／exit）、`movie.c`（17 个 `nn::movie` 强导入的侧表实现，不解码）、`nvn.c`（75 个 NVN 入口，未实现计数并返回 0）、`set.c`、`am.c`、`misc.c`、`lm.c`、`os_mem.c`（额度上限＋短授予） |
| 启动库 | `boot.c` 在库内部串 `sceAppUtilInit`→memory／budget→静态表→Loader→Kernel→Dispatch→fsRoots→time／input→实际 NPDM→原 `nn::init::Start`＋原 rtld callbacks。**当前入口没有调用它** |
| 图形 | `native_gxm.c`：真实 `sceGxmInitialize`、五块私有内存、context 所有权；`gxm_menu.c`：RT＋shader＋uniform＋`sceGxmDraw`＋`sceDisplaySetFrameBuf`，真机已跑到 Draw；`res_screen.c`：CDRAM 失败屏（无 GXM 依赖） |
| 资源 | `etc1_store.c` 扫 `ux0:/data/mhxx/etc1store` 的 manifest＋分片 blob，逐条核对名字与精确字节；`resource_check.c` 校验 5 个 exefs blob 与 romfs 非空 |

## 3. 明确缺口

- **服务**：AM／appletOE 只有部分命令；raw `hid` IPC 服务与共享 ring 未注册未实现；audio、media（subsdk0 只识别不 map／执行）、VI 未实现。
- **内存**：`GuestCreateSharedMemory`／`TransferMemory`／Physical 等返回非 0（无 fake 句柄）。
- **FS**：cmd22、临时文件 live 时 Commit、journal 递归 Delete／Clean、同 root 并行挂载均显式非 0。
- **图形**：NVN 场景提取未实现，材质库与 uniform 逆向未做；GXM 只到"能画一张 quad＋一行字"。
- **骨骼**：node→mesh 的关节映射仍未证明。可用的是"关节静止链按轴箱拟合到 mesh0 包围盒"，其**轴向符号**靠真机逐档比对确定（8 档里 6/7 都重合，因为该龙体在 x 上近似对称，符号无法由形状区分）；尚未与原始资产动画对照。CPU 蒙皮只覆盖 1468 个带权顶点，其余 9044 个顶点零权重、保持静止，直到 144 B 每 prim 块绑定解出。
- **入口**：游戏启动链（`rt_boot_start`）在归档里，但没有被当前入口调用；恢复它需要先定纹理路线。

## 4. 设备上真实跑过什么

| 事实 | 来源 |
| --- | --- |
| romfs 全量扫描：35,531 文件／2,321 目录／镜像 12.3 GB | 设备日志（romfs 层已于 11-09 按用户指示删除） |
| SDK／main `init_array` 105＋2334 项跑完，`[set] cmd 5` 18/18 项写入，`main_started=1` | 同上 |
| 9 个池请求全部短授予、零拒绝；堆 126,197,760 授予下启动期只用 64 KiB | 同上（v51） |
| `CreateThread` 首次真实成功（`core=-2` 折叠到第 3 用户核），`SetThreadCoreMask` 预启动接受 | 同上（v52／v53） |
| GXM：1 MiB 参数缓冲、DEFAULT 上下文、RT 960×544、shader＋uniform 成立；`TextureInitSwizzled(UBC3_1BGR)` 返回 0 | 同上（v26–v33） |
| v35 场景探针（怪物 + 地图，364k 索引、两张 BC3）已构建并打包，真机读数待回 | 本轮 |
| 骨线（v50）：`bones: 52 segments`, `edges drawn=52`, 两遍绘制（LESS + ALWAYS 叠加）在真机出现 | `debug/aot.log` 2026-11-11 21:32 |
| 骨架 pivot 源：`chain-fit`（关节静止链按轴箱拟合到 mesh0 原始包围盒）画出的骨架与龙体重合，用户实机确认；变体 7 `(---)` 与 6 `(+--)` 两档都重合 | 同上（用户确认） |
| 同一场景下 `own-vertices` 源（每节点主导权重顶点的质心）画出的骨边横穿身体：中位 29.5、最长 80.5 原始单位，龙身 124.3×45.4×120.1 —— 该源不是关节位置 | 主机实测，`tools/mhxx/scene_preview.py` |
| 骨架 t=0 蒙皮无静止变形：`vertices bit-identical 10512/10512`；`skin matrix identity 48/56 (max |S-I|=0.000)`（其余 8 个是相对偏移逐层累加的浮点舍入） | `debug/aot.log`（v50，chain-fit variant=7） |
| 模型绑定到该骨架（v51）：`chain-fit variant 7` 为默认源，蒙皮走同一张表；`skin bound: %u of 10512 vertices moved` 每 60 帧记录移动顶点数与最大位移；`CROSS` 冻结动作以便对比静止/绑定 | 构建 `switch-1.4-v118` / `production-native-v116`，读数待回 |
| `sceGxmDraw` 返回未公开码 `0x805b001f`（纹理数据指向 `.rodata`）；v34 改 CDRAM 暂存，**读数待回** | 同上 |
| `sceGxmInitialize` 带 `EXTENDED_FORMAT` 被拒 `0x805b0003`；DEFAULT 下调用 ETC1 纹理初始化直接崩进程 | 同上 |

Vita3K 只用于跑通 CPU 侧逻辑（压缩纹理初始化会让模拟器进程直接死，无返回码），不能替代真机结论。

# 实际状态

本页只写当前盘面：有什么、缺什么、哪些没验收。目标见[要求](requirements.md)，队列见[计划](plan.md)，
v64 实机证据见[验收记录](evidence/vita-native-scene-accepted-v64-v1/README.md)。

## 1. 当前盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp` `c25f1c88…`；输入 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源 `updated/romfs/nativeNX/`。**原版 romfs 只作开发机离线输入，PSV 不读取／挂载／构造镜像** |
| 生成器 | 维护副本 `tools/aot/`（MIT 保留）；`--original-instructions` 默认关、generate 显式传；neon／nso 与基准逐字节一致；`references/` 未改 |
| 生成 C | `build/mhgu-gen/switch-1.4-v10/`，gamelib id `7a0d2ff5f685605a`，383 个生成 C；生成物不提交 |
| ARM 归档 | 正式最后已核 `switch-1.4-v131`：414 对象，164,619,568 B，SHA-256 `782e1478…`，编译 rc0、零警告；v64 修复 commit `bdc0621`。当前源码（生产 boot 监管候选）**未重新 SDK 归档** |
| 生产 ELF | `production-native-v119/mhgugame-native.elf`，179,401,868 B，SHA-256 `6f6fc294…`；真实 SDK 链接 rc0，仅为场景诊断入口，不表示原版流程可运行。当前 `aot_main.c` 生产 boot 监管候选未 SDK 验证 |
| 轻量诊断 ELF | `diagnostic-scene-v131/mhgugame-native.elf`，19,562,188 B，SHA-256 `25cfc542…`；只有 `gxm_scene.o`／`native_gxm.o`／`res_screen.o` 三个图形对象，无游戏表／生成代码／强未定义；不是完整游戏链接 |
| v64 VPK | `build/vita-vpk/experimental-v105/MHGU-Scene64.vpk`，12,559,794 B，SHA-256 `3a712c46…`，TITLE_ID `MHGU00071`；实机已显示原资源场景 |
| v64 实机日志 | `debug/aot.log` 为 v64：`totalCalls=56 successCalls=56`，原 Draw `completedPairs=55`；捕获在 `docs/evidence/vita-native-scene-accepted-v64-v1/capture-v1/` |
| 场景内容 | 44 mesh（43 个地图材质 mesh＋1 个 actor mesh）、46 texture、pack 18,993,152 B、零截断；actor 5 材质批共享一条 10512 顶点 skin；地图固定 m24d/a01 五 MOD |
| 当前入口 | `aot_main.c` 双 compile 模式：默认生产 boot 监管候选（`rt_boot_start`＋main 结束／BUSY／RELEASED／owner／NPDM 监管），`MHGU_DIAGNOSTIC_SCENE_LINK=1` 为 v64 诊断场景；两者都不是已验收 game boot |
| 离线转换 | `tools/mhxx/vita_assets.py`，515 行，SHA-256 `33f2cfe9…`。m24d v2：68 identity／43 converted／25 out_of_scope／0 failed；native 16,103,936 B；ZIP 16,148,981 B／45 entries。inspect v1 全 SHA／CRC 通过；41 张 v64 地图 payload 逐字相同，2 张新增未用于旧场景。**仅纹理首阶段** |
| 旧解码线 | 根 `Makefile` 的 `vita-runtime` → `src/runtime/Makefile` → `src/app/vita_main.c`＋`src/compat/3ds/`，保留但不是本路线 |
| 设备验收 | **0/5 场景**（CG／菜单／选档／建角／村庄）；v64 诊断场景不属于这五项 |

## 2. 已实现并编入归档（按层）

| 层 | 内容 |
| --- | --- |
| 访存／装载 | `aot_memory.c` 真实 `sceKernelAllocMemBlock(USER_RW)`、alias／borrow pin、宽度感知 LD／ST；`loader.c` 真实 NSO／MOD0 三视图；`gamelib_static.c` 直接绑定表，不 dlopen |
| Kernel／Dispatch | `kernel.c` QueryMemory／heap／protect／TLS／原生线程／共享映射；`dispatch.c` 真实表、`rt_dispatch`／`rt_svc`／`rt_ticks`，未知入口 fail closed |
| IPC／服务 | `ipc.c` CMIF＋`sm:`／`fsp-srv`／`time:*`；`fs.c` 真实 `sceIo*`（save／SD）；IStorage 200／202／203 仍 error，**不恢复 RomFS storage**；`time.c` RTC／steady；`input.c` 30 个 `nn::hid` 名接 `sceCtrl`（仅 Npad0 FullKey） |
| HLE | `libc`／`abort`／`movie`（侧表，不解码）／`nvn`（75 入口，未实现计数返回 0）／`set`／`am`／`misc`／`lm`／`os_mem`（现存短授予，未等价／安全验收） |
| 启动库 | `boot.c` 串 `sceAppUtilInit`→memory／budget→静态表→Loader→Kernel→Dispatch→fsRoots→time／input→NPDM→原 `nn::init::Start`；生产入口候选未 SDK 验证 |
| 图形 | `native_gxm` context 所有权；`gxm_scene` 诊断场景（44 mesh／46 texture、逐 Draw uniform）；`res_screen` 无 GXM 失败屏 |

## 3. 明确缺口

- **服务**：AM／appletOE 只有部分命令；raw `hid` IPC 与共享 ring 未注册未实现；audio、media（subsdk0 只识别不 map／执行）、VI 未实现。
- **内存**：`GuestCreateSharedMemory`／`TransferMemory`／Physical 等返回非 0（无 fake 句柄）。现存 `os_mem`／kernel 短授予未做等价或安全验收；非 NULL 不代表请求范围全部真实映射，guest 可见容量必须与真实内存相符；本轮不改 WIP allocator、不宣称已修。
- **直接文件与资源入口**：PSV 不读／挂载／构造 RomFS 镜像，不恢复 fsp storage。`nn::fs` 的 `MountRom`／`OpenFile`／`ReadFile`／`GetSize` ABI 已核（FileHandle 4 B 等），但 ARC／TEX loader／callback 仍 unknown，直接文件 HLE 未实现；不加日志 forward 探针，不硬猜对象布局，不把 native BC bytes 当 TEX／ARC 返回 guest。
- **启动监管**：`rt_boot_start` 返回 OK 只代表线程 launch；生产候选虽已写 query `main_finished`、释放 BUSY、确认 `RELEASED` 且无 owner／NPDM 的流程，但**未 SDK 验证**，不能写“已接通”。
- **离线转换**：只有 TEX `0x13` BC1／`0x17` BC3 level 0；未知／非 TEX 明确 unsupported／out_of_scope；CG／BGM／GUI／LMT 无转换器，完整 game loader 与 runtime native loader 仍 pending；`gameComplete` 恒 false。
- **图形**：NVN 场景提取、完整材质库、雾／光照／lightmap、草 PGRS、mip 过滤与 LMT 未完成；当前是资产直读的 GXM 诊断场景。
- **骨骼**：v53 用户模拟器接受 ASSET target-f32／direct node rows、own-vertices pivot、measured-only 55 边；69 prim／10512 顶点，2378 个活动 slot 误映射已修。own-vertices 是主导权顶点质心诊断 pivot，不是原解剖 joint／inverse-bind 已证；v64 龙显示通过不扩为 LMT／原 joints／骨线全部 PSV 验收。
- **主线**：当前不是 game boot；下一队列是离线各类型 converter → 真实资源入口与直接文件 HLE → 原版 boot／CG／声音／菜单；下一正常节点仍是完整原版 CG → 可操作原版菜单（含音效），不按单个 bug 发 probe 包。

## 4. 验收边界

v64 已由用户确认：诊断包里的原龙、地图和天空贴图正常。它证明的是**诊断场景原资源显示**，不是完整游戏原版流程，也不是所有纹理格式／alpha／mip、完整材质／光照或 LMT 动画已验。
逐 Draw uniform 组合修复已在实机生效；各子改动未独立因果隔离，不能外推为所有 `SetDefault` API 普遍禁用，也不能声称已隔离单一黑屏根因。

**虚拟 RomFS 候选已撤回**：5 文件改动已把 `fs.c`、`gen_game.py` 精确恢复到 `build/vita-mainline-return-v1/mainline-source-before` 字节；`romfs.c/h` 是未编入的 WIP，保留但不属主线；IStorage 200／203／202 仍 error。archive132 被用户中断，`docs/evidence/vita-production-romfs-v1/archive-v1/` 只有 `started.json`，无 `result.json`／`exit.txt`，无进程，不能称 SDK 构建或链接成功／失败，也没有可引用 rc；之后未重试。正式最后归档仍是 v131，当前源码后续 boot 候选未 SDK 验证。详见[已撤回候选](evidence/vita-production-romfs-v1/README.md)。

旧失败、旧包、模拟器来源与撤回记录不改判：v53／v54 实机启动失败、Scene55–63 各轮问题、v63 container 误判回归均保留在 `docs/evidence/`；旧活动正文快照见 [历史归档](archive/README.md)。

## 5. 历史索引

- [v64 实机验收](evidence/vita-native-scene-accepted-v64-v1/README.md)
- [离线转换证据（texture 首阶段）](evidence/vita-offline-assets-v1/README.md)
- [已撤回的虚拟 RomFS 候选](evidence/vita-production-romfs-v1/README.md)
- [v64 文档整理运行](evidence/v64-mainline-return-v1/README.md)
- [逐 Draw uniform 生命周期](evidence/vita-uniform-lifetime-v1/README.md)
- [原 shader 离线核对](evidence/vita-original-shader-audit-v1/README.md)
- [v63 回归与撤回](evidence/vita-uniform-path-v1/v63-regression-capture-v1/README.md)
- [场景整合与 v53 模拟器接受](evidence/scene-native-layout-v1/README.md)
- [骨索引误映射](evidence/switch-mod-binding-v1/README.md)

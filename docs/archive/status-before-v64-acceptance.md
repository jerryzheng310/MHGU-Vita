<!-- HISTORICAL SNAPSHOT: NOT CURRENT INSTRUCTIONS. Original docs/status.md before v64 acceptance consolidation. Relative links in the original body resolve from docs/, not docs/archive/. Current route: ../status.md. Original SHA256 93d5f410f43e3a42dd61efd4f9925c0071ed6a7576f2095afab9a2d41dc6ab11 -->

# 实际状态

本页只写当前盘面：有什么、缺什么、哪些没验收。目标见[要求](requirements.md)，队列见[计划](plan.md)。

## 1. 盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp` `c25f1c88…`；输入 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源 `updated/romfs/nativeNX/` |
| 生成器 | 维护副本 `tools/aot/`（MIT 保留）；`gen.py` 增 `--original-instructions`（默认关，generate 总显式传），`lifter.py` 增双寄存器越界检查，neon／nso 与基准逐字节一致；`references/` 未改 |
| 生成 C | `build/mhgu-gen/switch-1.4-v10/`，gamelib id `7a0d2ff5f685605a`，383 个生成 C；生成物不提交 |
| ARM归档 | `build/vita-aot-game/switch-1.4-v131/libmhgugame.a`，164,619,568 B，SHA-256 `782e1478…`，414 对象，编译rc0、零警告；v64从恢复的v62基线修逐Draw uniform生命周期，v130回归候选保留但不复用 |
| 生产 ELF | `build/vita-aot-game/production-native-v119/mhgugame-native.elf`，179,401,868 B，SHA-256 `6f6fc294…`；真实 SDK 链接 rc 0，仅为场景诊断入口，不表示原版流程可运行 |
| 轻量诊断ELF | `build/vita-aot-game/diagnostic-scene-v131/mhgugame-native.elf`，19,562,188 B，SHA-256 `25cfc542…`；三个图形对象，无游戏表／生成代码／强未定义，entry零警告。不是完整游戏链接／功能验收 |
| 已撤回VPK | Scene63 `experimental-v104/MHGU-Scene63.vpk`（SHA `78a0137b…`）确认新增回归：container14被我方helper误拒为越界，首帧SCENE FAILED；原包和日志保留，**停止推荐使用** |
| 当前修复候选VPK | `build/vita-vpk/experimental-v105/MHGU-Scene64.vpk`，12,559,794 B，SHA-256 `3a712c46…`，TITLE_ID `MHGU00071`；原55Draw逐次Reserve/write/Draw，移除显式重绑及共享预留，不新增buffer／shader／标记；主机检查通过，**实机场景恢复待验，根因未确认** |
| 恢复参考VPK | 原`build/vita-vpk/experimental-v103/MHGU-Scene62.vpk`，12,561,012 B，SHA-256 `1c8a8f99…`，TITLE_ID `MHGU00071`；重核hash，未新建／重命名包。恢复到两个标记可见、原场景仍黑的受控状态，不是修复 |
| Scene62实机状态 | 用户看到青三角＋绿块；56Draw0，左上64采样为FFFFFF00、绿1024/1024。独立无uniform／纹理3D管线及颜色显示有正向证据；原VP矩阵／defaultUB与原FP纹理／tint路径已缩为两个候选 |
| Scene63回归责任 | 父未经核实就假定容器0为default、非0是显式槽，实测mvp/tint均14，在第一帧被本地拒绝。已撤回全部绑定helper／UB尾页／中心控制，三源码由事前真实副本恢复，无Git整仓重置、无用户WIP覆盖 |
| Scene61实机状态 | 用户看到绿块，Fill／Finish0，两次1024绿色、sentinel0；该缓冲transfer→回读→实际显示有正向闭环。55次Draw0、CPU identity／tint1仍不证明3D工作，后续集中查3D链路 |
| Scene60实机状态 | 全黑无绿；Fill请求RAW32被805b0009拒绝、Finish0后标记禁用，正向校准未成立。天空CPU快照identity／tint1正确，不证明GPU消费；不能把无绿归因显示链路 |
| Scene59成对日志 | PSV仍全黑，模拟器正常；两者55次Draw均0，却同报576清屏采样。当前回读通道不能单独证明实机无光栅输出；缓存改动未解决问题，不认定为根因 |
| Scene58实机状态 | 问题依旧；交接查询匹配，f0/f60各576采样均为CPUclear，未观察到天空改写采样区。不是全帧零fragment证明，不等于shader已排除或LCD是唯一根因 |
| Scene57实机状态 | 用户明确整屏纯黑、无右上角图标；46张纹理初始化0，CPU循环19260，但没有可见图像通过。单颜色buffer被下一帧重复清空是所有权风险，不宣称已证唯一根因 |
| Scene56实机状态 | 46张UBC InitSwizzled均0，staging地址正确，绘制调用无已报错；SetFrameBuf返回80024003（地址范围物理不连续），presented 0。不能据初始化成功宣称图像或骨架已通过 |
| Scene55实机状态 | 用户明确标注的新`debug/aot.log`证实进入main／GXM／shader初始化，但UBC Linear初始化返回805b0009，未显示3D场景；“romfs empty”是失败屏硬编码假图，不是资源检查结果。原包／日志保留 |
| 旧诊断 VPK | Scene54：88,313,604 B、SHA-256 `d2f0fe0c…`，原包保留。**用户报告v53／v54实机均无法启动，v54点图标立即C1-14738-3，二次黑屏关机；不要重复启动旧包** |
| 当前入口 | `src/platform/vita/aot_main.c` 的 `main` 调 `gxm_scene_show()`：怪物站在地图地表，Tegra→linear→GXM块级swizzle后的BC3／BC1压缩块由mapped staging供GPU采样，带深度绘制；右摇杆（ANALOG 模式）环绕相机，不自动退出 |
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
| 图形 | `native_gxm.c`：真实 `sceGxmInitialize`、五块私有内存、context 所有权；`gxm_menu.c`：RT＋shader＋uniform＋`sceGxmDraw`＋`sceDisplaySetFrameBuf`，有旧日志记录，实机来源未独立核实；`res_screen.c`：CDRAM 失败屏（无 GXM 依赖） |
| 资源 | `etc1_store.c` 扫 `ux0:/data/mhxx/etc1store` 的 manifest＋分片 blob，逐条核对名字与精确字节；`resource_check.c` 校验 5 个 exefs blob 与 romfs 非空 |

## 3. 明确缺口

- **服务**：AM／appletOE 只有部分命令；raw `hid` IPC 服务与共享 ring 未注册未实现；audio、media（subsdk0 只识别不 map／执行）、VI 未实现。
- **内存**：`GuestCreateSharedMemory`／`TransferMemory`／Physical 等返回非 0（无 fake 句柄）。
- **FS**：cmd22、临时文件 live 时 Commit、journal 递归 Delete／Clean、同 root 并行挂载均显式非 0。
- **图形**：NVN 场景提取、完整材质库与 uniform 逆向未完成；当前是资产直读的 GXM 诊断场景，不是原版游戏渲染流程。
- **骨骼**：em071 的69 prim／10512顶点已按完整FVF解出原始骨索引与权重。**用户在模拟器画面中确认最后切换的ASSET f32＋own-vertices pivot＋measured-only骨线与龙体拟合，不是实机验收**，当前已固定此组合并移除其他绑定诊断切换。最后日志的variant7不作用于own-vertices，不能误记为chain-fit验收。方法见[图形路线](graphics.md#已确认的-em071-身体骨线拟合方法)。pivot均值不等于已证明的原始inverse-bind；动作仍为procedural，LMT原版动作未解。旧“9044顶点无权重／需从144 B块补权重”是解码误判；未知FVF明确拒绝。推导权重保留为历史备选，**旧版地图与龙体纹理目测均不匹配；新原生布局修正版完成主机检查，实机未验**。
- **入口**：游戏启动链（`rt_boot_start`）仍在完整归档里，当前Scene64轻量诊断仍不链接它或游戏表，基于恢复v62后的原Draw生命周期整改。默认完整AOT链接模式保留，但不表示巨大生产镜像已解决硬件装载；CG／菜单主线尚未运行。

## 4. 日志／画面记录及来源更正

v53／v54阶段，用户明确旧日志来自模拟器、实机无日志；此前将旧记录称为“真机通过”是证据分类错误。
后续Scene55实机日志确认main已运行但UBC Linear失败；Scene56确认46张Swizzled初始化0、LCD提交不连续失败；**Scene57虽未再报提交错误、CPU持续循环，用户仍明确全黑**。Scene58交接及回读API0但576采样仍CPUclear。这些均不是3D画面通过。
原始日志分别保留；最新见[逐Draw uniform生命周期候选](evidence/vita-uniform-lifetime-v1/README.md)与[原shader／模拟器离线核对](evidence/vita-original-shader-audit-v1/README.md)，此前见[v63回归与撤回](evidence/vita-uniform-path-v1/v63-regression-capture-v1/README.md)，此前见[独立3D三角校准](evidence/vita-triangle-calibration-v1/README.md)，此前见[typed Fill校准修正](evidence/vita-calibration-v1/README-v61.md)，此前见[正向校准包](evidence/vita-calibration-v1/README.md)，此前见[3D颜色采样与输入可见性](evidence/vita-raster-hardware-v1/README.md)，此前见[纯黑与交接修正](evidence/vita-black-frame-v1/README.md)，此前见[扫描输出修复](evidence/vita-scanout-hardware-v1/README.md)，此前见[实机UBC修复](evidence/vita-ubc-hardware-v1/README.md)及[旧来源更正](evidence/vita-launch-v54-v1/README.md)。
下表历史数值保留供追溯，来源尚未独立核实的早期条目不作设备通过证明。

| 事实 | 来源 |
| --- | --- |
| romfs 全量扫描：35,531 文件／2,321 目录／镜像 12.3 GB | 设备日志（romfs 层已于 11-09 按用户指示删除） |
| SDK／main `init_array` 105＋2334 项跑完，`[set] cmd 5` 18/18 项写入，`main_started=1` | 同上 |
| 9 个池请求全部短授予、零拒绝；堆 126,197,760 授予下启动期只用 64 KiB | 同上（v51） |
| `CreateThread` 首次真实成功（`core=-2` 折叠到第 3 用户核），`SetThreadCoreMask` 预启动接受 | 同上（v52／v53） |
| GXM：1 MiB 参数缓冲、DEFAULT 上下文、RT 960×544、shader＋uniform 成立；`TextureInitSwizzled(UBC3_1BGR)` 返回 0 | 同上（v26–v33） |
| v35 场景探针（怪物 + 地图，364k 索引、两张 BC3）已构建并打包，真机读数待回 | 本轮 |
| 骨线（v50）：`bones: 52 segments`, `edges drawn=52`, 两遍绘制（LESS + ALWAYS 叠加）在旧画面记录中出现，非已核实机结果 | `debug/aot.log` 2026-11-11 21:32 |
| 骨架 pivot 源：`chain-fit`（关节静止链按轴箱拟合到 mesh0 原始包围盒）旧画面反馈为骨架与龙体重合，非实机验收；变体 7 `(---)` 与 6 `(+--)` 两档都重合 | 同上（用户确认） |
| 旧骨索引错置版本的`own-vertices`质心骨边横穿身体：中位29.5、最长80.5原始单位；不能用该旧版本的结果否定修正索引后的全量资产权重质心 | 历史主机实测；原始错置已在`switch-mod-binding-v1/`复算确认 |
| 骨架 t=0 蒙皮无静止变形：`vertices bit-identical 10512/10512`；`skin matrix identity 48/56 (max |S-I|=0.000)`（其余 8 个是相对偏移逐层累加的浮点舍入） | `debug/aot.log`（v50，chain-fit variant=7） |
| 旧仅1468顶点绑定方案未达到整只龙绑定，用户反馈身体仍未跟随；推导权重后被用户认可为备选 | 用户画面反馈；不作为实机或原版资产绑定通过证据 |
| 用户最后认可组合：ASSET f32 direct node rows，coverage10512/10512；own-vertices pivot，measured-only=yes，55骨段；身体／骨线拟合通过。仍是procedural动作，不表示原版动画验收 | `docs/evidence/scene-native-layout-v1/accepted-v53-capture-v1/`保存的模拟器日志＋用户对模拟器画面的确认 |
| 旧版龙与地图纹理目测不匹配，原因含UV误读、龙单表覆盖多材质、Switch blocklinear字节直接按线性采样、铺砖UV被CLAMP | 用户模拟器画面反馈＋原始MOD/MFX/MRL/TEX复算；原失败不改判 |
| 当前m24d/a01全区静态主体：五MOD／43地图材质mesh＋一条蒙皮流的5个龙材质批次，46纹理，SDL放置c00/c01；原生UV0、BC离线去块、ABGR＋REPEAT，零截断。落点空间硬门及float32反读通过 | [场景整合证据](evidence/scene-native-layout-v1/README.md)：正式生成、Vita编译链接、VPK检查rc0；**用户实机启动失败，无实机画面／日志** |
| 完整草层、items/effects、完整雾／光照／lightmap、材质alpha规则与原版LMT尚未实现；不能把五MOD静态主体称作完整原版效果 | 同上；不以猜测草或替代菜单冒充完成 |
| `sceGxmDraw` 返回未公开码 `0x805b001f`（纹理数据指向 `.rodata`）；v34 改 CDRAM 暂存，**读数待回** | 同上 |
| `sceGxmInitialize` 带 `EXTENDED_FORMAT` 被拒 `0x805b0003`；DEFAULT 下调用 ETC1 纹理初始化直接崩进程 | 同上 |

模拟器、CPU计数、SDK rc0不能替代实机图像。Scene58采样仍CPUclear；Scene59修context ring可见性约定并撤回未证实必需的opaque／启动blackout覆盖，不再叠加stencil或clip猜改。v59实机仍黑，模拟器正常却同报清屏采样，须先校验观测通道与存储契约，不再据此单独排除显示链路。用户已授权Scene60正向校准：GPU写入已知绿色32×32块并回读，CPU snapshot记录天空uniform，不改shader／光栅状态／相机；v60实机Fill请求被UNSUPPORTED拒绝、未写绿；v61修typed ABGR后实机绿块可见、1024/1024回读一致，2D控制链路成立；原3D仍黑。用户已批准v62独立无uniform／纹理3D青三角对照，原55Draw／shader／资产／相机不改，实机已确认独立青三角与绿块可见，原场景仍黑；v63错误地把container14拒绝为越界，已确认新增回归并撤回。v64以恢复的v62为基线，将原Draw统一到逐次预留／写入／消费，不重新映射容器，不增资源或标记。原shader重编逐字相同，未作为替换理由；新候选能否恢复原场景尚待PSV，不声称根因已证，所有旧失败不改判。

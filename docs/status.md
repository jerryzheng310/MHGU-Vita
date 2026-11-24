# 实际状态

本页只写当前盘面：有什么、缺什么、哪些没验收。目标见[要求](requirements.md)，队列见[计划](plan.md)，
v64 实机证据见[验收记录](evidence/vita-native-scene-accepted-v64-v1/README.md)；独立 v16 CG 已获用户确认，见[CG 技术基线](native-movie-playback.md)与[主线续接](mainline-resume.md)。

## 1. 当前盘面：原版启动入口（2026-11-21，v243 构建工作目录）

- **生产入口已移除宿主四屏、独立 CG、离线菜单和 `boot_guest.flag`。** 直接启动原版 `main`/`sdk` 的 AOT 线程。旧菜单的光标只是遍历贴图 quad；原版五项光标、确认、帮助文案由游戏 `0x87b544` 状态机执行，不在 Vita 主程序里重造。原二进制的调用点、实际 GUI/GMD/TEX 加载器及绘制接缝见 [格式 §14](formats/switch-arc-tex-mod-gui.md#14-原版标题运行期接缝mhgu-140arm32)。
- **当前生产链接检查点（2026-11-24，`glyph-render-v2`，源码基线 `d3d2c56` 加上本轮未提交的工作树）**：435 个目标对象（`title_font_atlas.o` 已在其中），GAMELIB_ID `6e1647509944eb7e`，归档 `e7979cba…`；`production/mhgugame-native.elf` 160,492,956 字节，SHA-256 `a6450d11c46fa42402491da3a639ae991617108198ee86dc31c591d49d306fd0`；VitaSDK 链接 rc0，两支 ELF strong U 为 0；Scene64 诊断 ELF 仍逐字节 `fa2ba849…`（19,549,784 B，等于已验收基线，且不拉入任何 glyph 对象）。本轮把菜单文字的**渲染**接上：`title_glyph_capture` 的两个受审 LR 多了 issue sink（`boot.c` 注册到 `title_gui_present`），glyph 与原 2D quad 进同一有序队列并按原消费序排水；只渲染受审的 SPK 547／6240，同键其余候选计数不渲染，未受审拒绝；新添自写 GXP 一对（`tools/vita/build_title_glyph_gxp.py` → `title_glyph_gxp.h`，两轮离线编译逐字节一致）与 `title_frame_enable_glyph`／`title_frame_draw_glyph`（CPU 侧按 `0xffff` 切 IB、每段必须恰好 4 索引、stride-32 逐字展开与 48／432／16 B 逐字上传）。证据：GXP 两轮一`glyph-render-gxp-build-a-v3`／`-b-v3`（逐字节相同），正式链以 `-v2` 为最终代码（`glyph-render-{archive,production-link,scene64-link,inspect}-v2`；`-v1` 是首次跑通，本轮收尾加了一项扩展顶点预算前置检查），编译探针对最终代码为 `glyph-render-compile-probe-v3`；**未跑设备**，不声称出画。上一链接检查点 `tex-multilevel-passthrough-v1`（434 对象、160,480,632 B、SHA `3136232…`）与 `font-atlas-chain-v3`（`d3d2c56` 的原型图集链）降为历史检查点；NVN 解析 477／绑定 473／毒化风险 0 沿用上一检查点计数，本轮未重跑。含冷启动（`302727a`）、glyph 观察（`7954c74`）、音频音量/Delay（`bc96be0`）、pool 校验（`c7d5702`）、sound 四类型放行（`733e1a1`）、多级 TEX／无 TTX 回落（`68a4756`）与字体页→图集→GXM（`d3d2c56`；均未实机）。这不是实机运行或原版流程验收。此前 `sound-acceptance-v1`（源码 `733e1a1`、434 对象、160,480,248 B、SHA `c20ec93a…`）、`title-audio-pool-v1`（160,480,024 B、SHA `6ca9d37f…`）、`title-audio-hle-gaps-v1`（160,479,984 B、SHA `119f0757…`）、`title-glyph-observer-v1`（160,479,556 B、SHA `54f07c82…`）、`title-coldstart-order-v1`（160,478,664 B、SHA `33c885ba…`）、`nvn-event-family-v1`（160,477,772 B、SHA `59135d5a…`）与 v243 初始空 `build/` 重建（425 对象、160,269,964 B、SHA `3294096f…`，GAMELIB_ID `6e1647509944eb7e`）保留为历史检查点，不作为当前产物。
- **资源进展**：`build/native-title-v243/native-cpu/` 有 25 条原 80 字节 key 的 MRSC v1 记录；与 ARC 的严格解压内容逐项相等（SPK 1、GUI 11、GMD 13）。原 `rGUI`/`rGUIMessage` 加载器复用原 `MtMemoryStream` ABI，不另写布局／菜单。`warning_eng` 和 `title_eng` 的宿主索引仍未发布。准备层包现在按**路径声明 route**：`root.arc`＝`host_index`（92 B 索引），`warning_eng`／`title_eng`／`loc/arc/title.arc`／`loc/arc/resident.arc`＝`verbatim_container`；`"active": false` 只表示未发布宿主索引，不再读成成员无路径。`resident.arc`（197 成员、15,895,979 B，尺寸／SHA 钉死）已按 verbatim 直读入包，打包器另对 verbatim ARC 校验：属于该容器的 store 行必须在部署条目表内且严格解压 SHA==行 SHA（30 行＝容器 29＋宿主索引 1，正例通过；`pack-resident-v1` 75 成员）。TTX 层现为 23 标题键＋`resident` 4 张单级 TEX（27 文件，10 张字体页多级仍走原路径）。逐成员审计结论：`warning_eng` 6/6、`title_eng` 41/41 现有加载路径，`resident.arc` 5 store 行＋4 张单级 TEX 走 TTX＋53 个已审 sound 走容器 fall-through，仍开放＝字体页运行期内容、多级 GXM 渲染、设备消费未验；状态仍 `NOT_READY`。`movie00-media-v2/` 已生成单片 `catalog.bin` 和 `clips/`，6,780 视频 AU、10,603 音频包，索引和流 SHA 已独立核对。[重建命令](native-media.md#从原片重建单片-movie00)。旧 store 因输出父目录缺失的失败仍在 `evidence/movie00-store/`；新结果仅为媒体子树，未组装完整资源 ZIP。
- **CG 源码历史检查点 `4f4c80e`，未上机**：原 `uMovie` 已选槽和原全屏 quad 经 `0xa6a30c` 的已验证 present 分支提交给原生 GXM。只覆盖该 YUV 分支，不在 Decoder 提交时抢先显示；同线程和同对象校验失败不提交。使用[原版 `FYUVDecoder` 常量](formats/movie-fyuvdecoder.md)。`build/native-title-v243/cg-connected-v1/` 429 对象，生产及 v64 VitaSDK 链接 rc0；符号检查确认生产 `rt_boot_start` 调用该桥、诊断不拉入该桥或 guest AOT。旧 `title-render-cg-strict-v2` 编译失败保留。新的生产 ELF 未发 VPK、未做实际画面、音画同步或首播可达验收。
- **TEX 已准备，标题仍未闭合**：20 张[原单级 TEX](formats/title-texture-store.md)已接原 `rTexture` factory/low 生命周期，基线 `build/native-title-v243/title-single-tex-v1/` 的 431 对象及生产／诊断链接通过。后来已校验跨 ARC 的四份相同纹理 cache 命中，三张 RGBA8 的完整 31 级 mip 已离线写成 TTX v2 并与源逐级校验；Vita 直读层通过 v2 的严格 ARM 编译，但原 factory 的质量选级仍未接通，不把 v2 当作已使用。`warning_eng` 和 `title_eng` 的索引仍 inactive。
- **原 GUI 与 glyph 队列已安装，未实机**：`boot.c` 在 `title_movie_present_install` 后调用 `title_gui_capture_install(NULL, title_gui_present_issue_sink, NULL)`，并在 `title_glyph_capture_install()` 成功后 `title_glyph_capture_set_issue_sink(title_gui_present_glyph_issue_sink)`；`title_movie_present.c` 是唯一帧写者，按 begin→同一有序队列（2D 与 glyph 按原消费序交错）→可选 YUV→end→frame_done 发布， glyph 程序对也只 enable 一次，失败则只跳过 glyph 条目且不动 2D／movie。2D 仍只接受四个已审 GUI Texture 2D variant 的 10 条判据；glyph 只接受 SPK 547／6240 并复用同一组 fixed-receipt 判据；非整屏 scissor、其它 blend/拓扑不覆盖，未受审 program 不渲染。安装或绘制失败 fail-closed，不发布半帧；尚无设备像素、latch 或原流程验收。70 条[原音效与标题 BGM](formats/title-audio-source.md)已可复现离线解码，但原 sound request/`audren:u` 与设备部署未接通。不用假菜单或独立播放代替。
- **旧包不是交付**：`vpk-v1/` 中的 v243 VPK 和资源 ZIP 是上述 CG 接入前的启动构建，只有启动模块和部分准备资源；不要安装它来验收黑屏。原 Git v64 诊断实机验收与独立 v16 `movie05` 验收各守原范围，不计入原版流程。

## 原记录：v184 集成与独立诊断（非当前构建指引）

| 项 | 状态 |
| --- | --- |
| 当前源码检查点 | v184 源码链：v182 `4010b2b…`（nvnBufferMap）→ v183 `eef8a5c…`（NVN buffer 表 256→32768，覆盖一次 root SPK 加载实测 12,614–18,925 个存活 shaderData buffer）→ v184 `93375a0…`（SPK kind2 profile＋预验证／借流／Read detour 桥）。均 425 对象、0 编译警告，生产／诊断双 VitaSDK 链接 rc0、strong undefined 0。**仅源码／交叉编译检查，不是 PSV 运行、功能或原版流程验收**；未实机，原版流程 0/5；v153 后无新 SELF／VPK，候选包未闭合、不推荐安装。见[v184 build](evidence/vita-original-consumers-v1/spk-native-bridge-build-inspect-v184/summary.json)／[v184 提交](evidence/vita-original-consumers-v1/spk-native-bridge-source-commit-v184/summary.json)／[present 边界](evidence/vita-original-consumers-v1/ngr-window-present-build-inspect-v181/present-source-and-boundary-proof.json)／[边界 audit](evidence/vita-original-consumers-v1/window-present-boundary-audit-v1/summary.json)。v181 Present 首稿 49918 越界编辑历史保留、不判合规。 |
| 基准与输入 | 只读 `references/MHGURecomp` `c25f1c88…`；输入 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源 `updated/romfs/nativeNX/`。**原版 romfs 只作开发机离线输入，PSV 不读取／挂载／构造镜像** |
| 生成器 | 维护副本 `tools/aot/`（MIT 保留）；`--original-instructions` 默认关、generate 显式传；neon／nso 与基准逐字节一致；`references/` 未改 |
| 生成 C | `build/mhgu-gen/switch-1.4-v10/`，gamelib id `7a0d2ff5f685605a`，383 个生成 C；生成物不提交 |
| 历史 v153 ARM 归档 | `switch-1.4-v153`：420 对象，全部 compilerRc0、零编译警告；原 AVC／AAC HLE 新接显式 EOS4／四 guest EventType 通知。gamelib `7a0d2ff5f685605a`／`--original-instructions`／ABI 不变；GXM 绘图／资产源未改 |
| 历史 v153 生产 ELF | `production-native-v153/mhgugame-native.elf`，160,037,892 B，SHA-256 `ce2da6b1…`；SDK 链接 rc0，native AVC 6＋MV 8 个 API，ABI elf32／v7／vfp 各 420、strong undefined 0；**未实机，仅产出未就绪的集成候选 VPK** |
| 历史 v153 轻量诊断 ELF | `diagnostic-scene-v153/mhgugame-native.elf`，19,562,512 B，SHA-256 `88849ce6…`；与 v151 逐字节相同，新 native AVC／MV provider 未拉入；未引入 runtime trace，渲染源／资产不变，原 Scene64 验收包保留 |
| v64 VPK | `build/vita-vpk/experimental-v105/MHGU-Scene64.vpk`，12,559,794 B，SHA-256 `3a712c46…`，TITLE_ID `MHGU00071`；实机已显示原资源场景 |
| v64 实机日志 | `debug/aot.log` 为 v64：`totalCalls=56 successCalls=56`，原 Draw `completedPairs=55`；捕获在 `docs/evidence/vita-native-scene-accepted-v64-v1/capture-v1/` |
| 场景内容 | 44 mesh（43 个地图材质 mesh＋1 个 actor mesh）、46 texture、pack 18,993,152 B、零截断；actor 5 材质批共享一条 10512 顶点 skin；地图固定 m24d/a01 五 MOD |
| 当前入口 | 默认生产 `rt_boot_start`＋main 结束／BUSY／RELEASED／owner／NPDM 监管已交叉编译／链接；`MHGU_DIAGNOSTIC_SCENE_LINK=1` 保留 v64。`rt_boot_start` OK 只表示线程已 launch，不表示 CG／UI 就绪 |
| 直接文件接口 | `MountRom`／`QueryMountRomCacheSize` ABI 适配转调原 SDK `MountHost`，原 SDK 构造 mount/accessor／FileHandle；fsp cmd17 返回真实只读 HostFs，根为 `ux0:/data/mhxx/data/native/cpu`。根必须实际存在，不造空树假 ready；**未完成原 ARC／TEX native seam** |
| 原版影片／独立 CG | 10 段离线原生流／索引共 32,915 视频 AU／51,490 音频包，media tree 为 30 文件／1,116,441,533 B。**v16 movie05 已实机完整播放并获用户确认**：1535 帧顺序呈现、2403 音频块排空，四槽 queue 最大 pending3／结束0。catalog/store/native AAC/AVC/GXM/AudioOut 已在独立包执行；原 AVC `(1,4,1)` 对原 mode1 实现 polling 方法子集已证。v153 生产 guest Decoder 已接原 AVC flags0／真实 NV12 copy、MV 4 lease、source metadata、8 keys、`video/raw` MIME，并接显式 EOS4／真实尾帧 drain／四 guest events（均未实机）；flags2／seek／video Flush／原 GXM 未接；AudioOut 在 v153 时点未接，其后 audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查，但菜单 BGM／音效、其它音频协议及原流程仍未闭合、未实机。见[技术基线](native-movie-playback.md) |
| 离线转换 | `tools/mhxx/vita_assets.py`，515 行，SHA-256 `33f2cfe9…`。m24d v2：68 identity／43 converted／25 out_of_scope／0 failed；native 16,103,936 B；ZIP 16,148,981 B／45 entries。inspect v1 全 SHA／CRC 通过；41 张 v64 地图 payload 逐字相同，2 张新增未用于旧场景。**仅纹理首阶段** |
| 旧解码线 | 根 `Makefile` 的 `vita-runtime` → `src/runtime/Makefile` → `src/app/vita_main.c`＋`src/compat/3ds/`，保留但不是本路线 |
| 生产集成 VPK（未就绪候选） | **保留的历史 v153 候选** `build/vita-vpk/mainline-integration-v153/MHGU-Mainline-WIP.vpk`，75,954,165 B，SHA-256 `71322c6a…`，TITLE_ID `MHGU00071`。仅程序／SFO，非原 CG→菜单可玩版，不建议安装覆盖已验收 CG；无完整资源 ZIP。见[产物边界](evidence/vita-mainline-movie-v1/mainline-integration-v153.md)。旧 v133 NOT-READY 保留 |
| 设备验收 | 独立原片 CG 播放与 Scene64 原资源显示已验收；**原游戏整合流程仍 0/5**（开场 CG／菜单／选档／建角／村庄），不以独立包自动充数 |
| 运行日志 | 维护入口每次启动先 Remove 旧日志并 EXCL 新建；aot/trace 仅 READY 才追加本次文件，初始化／失败 console-only。本轮代码已交叉编译，设备删除／权限失败行为未另行实测 |

## 2. 已实现并编入归档（按层）

| 层 | 内容 |
| --- | --- |
| 访存／装载 | `aot_memory.c` 真实 `sceKernelAllocMemBlock(USER_RW)`、alias／borrow pin、宽度感知 LD／ST；`loader.c` 真实 NSO／MOD0 三视图；`gamelib_static.c` 直接绑定表，不 dlopen |
| Kernel／Dispatch | `kernel.c` QueryMemory／heap／protect／TLS／原生线程／共享映射；`dispatch.c` 真实表、`rt_dispatch`／`rt_svc`／`rt_ticks`，未知入口 fail closed |
| IPC／服务 | `ipc.c` CMIF＋`sm:`／`fsp-srv`／`time:*`；`fs.c` 真实 `sceIo*`（save／SD／只读 prepared files）；IStorage 200／202／203 仍 error，**不恢复 RomFS storage**；`time.c` RTC／steady；`input.c` 30 个 `nn::hid` 名接 `sceCtrl`（仅 Npad0 FullKey） |
| HLE | `libc`／`abort`／`fs_mount`（原 SDK MountHost 转接）／`movie`（真实 Extractor／metadata／Buffer；AAC／原 AVC flags0 视频 HLE、真实 NV12、显式 EOS4 与四 guest EventType 通知，16＋19 槽有真实映射数据页；flags2／seek／video Flush 未支持，未上机；FindInt64 8B、FindRect 栈参数已修）／audio（audout:u／IAudioOut→真实 AudioOut，未实机）／native_resources（原 LMT factory 桥，未激活完整资源根）／`nvn`（473/477 协议入口，无 NVN renderer；GUI Texture2D receipt→title_frame，未实机）／`set`／`am`／`misc`／`lm`／`os_mem`（现存短授予，未等价／安全验收） |
| 启动库 | `boot.c` 串 `sceAppUtilInit`→memory／budget→静态表→Loader→Kernel→Dispatch→fsRoots→time／input→NPDM→原 `nn::init::Start`；生产监管已 SDK 编译／链接，不等于原版流程成功 |
| 图形 | `native_gxm` context 所有权；`ngr_renderer`（受控原 Draw／指定 RT 同步呈现源码，未实机）；`gxm_scene` 诊断场景（44 mesh／46 texture、逐 Draw uniform）；`res_screen` 无 GXM 失败屏 |

## 3. 明确缺口

- **服务**：AM／appletOE 只有部分命令；raw `hid` IPC 与共享 ring 未注册未实现；audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查，但菜单 BGM／音效、其它音频协议及原流程未闭合、未实机；media（subsdk0 只识别不 map／执行）、VI 仍未实现。
- **内存**：`GuestCreateSharedMemory`／`TransferMemory`／Physical 等返回非 0（无 fake 句柄）。现存 `os_mem`／kernel 短授予未做等价或安全验收；非 NULL 不代表请求范围全部真实映射，guest 可见容量必须与真实内存相符；本轮不改 WIP allocator、不宣称已修。
- **直接文件与资源入口**：文件接口适配已实现并 SDK 链接；原资源 factory 已源接 LMT；root SPK（rShaderPackage）已源接（v182–v184：nvnBufferMap／buffer 表 32768／预验证＋借流＋Read detour 桥，LMT 16MiB 上限不变、SPK 独立 64MiB profile）并在宿主机按字节精确 stage（spk-stage-v1：1 成员 58,841,740 B，nativeRootReady 仍 false）。首个 open 链静态追踪：File::Open 本体 raw 0x82b1ec–0x82b553（vtable slot+0x18→nn::fs::OpenFile PLT 唯一 BL 0x82b4d0；两前置钩子：vtable+0x1c 与 GOT 全局函数指针 path 旁路）；File 类满足 stream ABI（Read@base+0x34、Size@base+0x4c），provider 的 stream 参数即已打开的 File；root manager 为单一类（vtable GOT 0x183cc2c；0x3dedd4 构造、0x3dee74 就地 reset，同一 vtable 同一全局，先前“两实例”系 literal 误当 GOT 已撤回）、CStr 前缀 '\resource'/'\nativeNX'（空基路径）；按名解析 vptr+0x30→0x3def38→0xbcad18（归一化＋64位哈希 0x7cbdb4＋+0x4034 桶表）；ARC provider 入口 0xb39f58 经 stream 读 ARC\0/ARCS/ARCC 头（版本 0x11）；路径拼装已闭合：loader 0xbcb0d0 用 "%s\\%s.%s"（前缀 [mgr+0x4024/0x4028] '\\resource'/'\\nativeNX' 按 entry flag bit0x10、名 entry+8、扩展 entry vtable+0x1c）→0x82a440→0x82b1ec→nn::fs::OpenFile（mode17）；boot 侧请求名部分定位：system\\texture\\* 7 名字（romfs 散 .tex 直文件）；root ARC 请求名 'sa\\NX\\root' 经 'sa\\%s\\' 平台格式构造，路径＝nativeNX\\sa\\NX\\root.arc；loader 后续 File::Open→流包装→entry vtable+0x2c→复位已证；全桥接 ARC 部署只需原 header+table（root.arc 实读 92B）。完整资源根／其余必需类型／原 ARC member 与 native TEX GPU 消费接缝仍未闭合。统一存储根目录是静态启动前置条件；设备上该目录是否存在尚未知，暂无部署证据不等于已发生目录缺失或首次 open 失败，root.arc 仅候选、首个 open 未证。已查的两个 entry-stream read 均无条件解压，不能改 flags=0 冒充直读；不恢复 RomFS storage，不给 guest 返回 native BC 冒充 TEX／ARC，不猜对象布局。
- **启动监管**：生产入口已 SDK 编译／链接，未实机启动验收。生产 fatal 路径的持久日志仍有缺口；线程 launch、ELF LOAD 大小或非 NULL 分配都不证明 UI 就绪／Vita RAM 可加载。
- **离线转换／媒体**：TEX 仍为 BC1／BC3 level0 子集；电影十段离线准备完成，独立 movie05 音画已验收，生产 guest 视频 Decoder flags0 已接真实 NV12，显式 EOS4／四事件已编译；audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查，但菜单 BGM／音效、其它音频协议、skip／discard／clipEnd 调度、原 GXM 呈现接入与原流程未闭合、未实机；不能用 native 指针冒充 guest Buffer。BGM／GUI、完整 game/native 资源 loader 未闭合；LMT 已源接，其它必需类型／完整资源根未闭合；238 类未识别类型不算已转换，`gameComplete` 恒 false。
- **图形**：当前标题链是 NVN 协议入口＋GUI Texture2D receipt→`title_frame` 原生 GXM（已安装、已链接、未实机）；v181 NGR 受控 XYUV/WindowRT 源码子集不是当前主线，未证明原 CG／菜单调用落到该子集；完整材质库、雾／光照／lightmap、草 PGRS、mip 过滤未完成；LMT 已源接但应用边界未闭合，v64 仍是资产直读的 GXM 诊断场景。
- **骨骼**：v53 用户模拟器接受 ASSET target-f32／direct node rows、own-vertices pivot、measured-only 55 边；69 prim／10512 顶点，2378 个活动 slot 误映射已修。own-vertices 是主导权顶点质心诊断 pivot，不是原解剖 joint／inverse-bind 已证；v64 龙显示通过不扩为 LMT／原 joints／骨线全部 PSV 验收。
- **主线**：CG 专项已结束；v153 原 AVC／AAC data HLE 已接显式 EOS4／四事件，原 caller flag／SignalEvent thunk 静态证据已闭合。原 game Draw／Present 现仅有 v181 源码检查点，未实机、未接成原版流程；audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查，但菜单 BGM／音效、其它音频协议及原流程未闭合、未实机；原资源 factory 已源接 LMT 与 root SPK（v182–v184，均未实机），完整资源根／菜单转换未闭合。新 VPK 仅 v153 集成候选且未闭合，不推荐安装。下一正常实机仍是原版开场 CG → 可操作原版菜单（含音效）→ 选档／建角／进村，整体 0/5，不因候选包存在逐函数请用户测。

`1018805`／v140 后发现五个 Movie 状态宏误写成十进制，已按原库改为显式十六进制并加 C11 编译期约束；
旧编译／复核不能证明当时的 wire 值正确，原提交不改写。见[数值修正记录](evidence/vita-first-native-release-v1/movie-wire-status-correction.md)。

Decoder 首轮的锁重入／owner 丢失已另修；v143 虽编译通过仍被 ABI 复核 BLOCK，原结果保留，v144 修正后才获子集静态复核 OK。
v153 支持 flags4 EOS 与四 guest EventType 通知，但 flags2／seek／video Flush 与完整异步 SDK／格式语义仍未等价；不据此称 SDK 全实现。v152 编译成功但事件并发复核 BLOCK，已留原记录；v153 修复后通过限定静态复核。见[媒体边界](native-media.md)。

## 4. 验收边界

v64 已由用户确认：诊断包里的原龙、地图和天空贴图正常。它证明的是**诊断场景原资源显示**，不是完整游戏原版流程，也不是所有纹理格式／alpha／mip、完整材质／光照或 LMT 动画已验。
逐 Draw uniform 组合修复已在实机生效；各子改动未独立因果隔离，不能外推为所有 `SetDefault` API 普遍禁用，也不能声称已隔离单一黑屏根因。

**虚拟 RomFS 候选已撤回**：5 文件改动已把 `fs.c`、`gen_game.py` 精确恢复到 `build/vita-mainline-return-v1/mainline-source-before` 字节；`romfs.c/h` 是未编入的 WIP，保留但不属主线；IStorage 200／203／202 仍 error。archive132 被用户中断，`docs/evidence/vita-production-romfs-v1/archive-v1/` 只有 `started.json`，无 `result.json`／`exit.txt`，无进程，不能称 SDK 构建或链接成功／失败，也没有可引用 rc；之后未重试。后续 v133–136 是另行授权的新构建，v136 已完成生产／诊断链接；不补造 archive132 的结果，也不把未就绪的集成产物称为功能通过。详见[已撤回候选](evidence/vita-production-romfs-v1/README.md)。

旧失败、旧包、模拟器来源与撤回记录不改判：v53／v54 实机启动失败、Scene55–63 各轮问题、v63 container 误判回归均保留在 `docs/evidence/`；旧活动正文快照见 [历史归档](archive/README.md)。

## 5. 历史索引

- [当前首版准备事实与失败记录](evidence/vita-first-native-release-v1/README.md)
- [已验收原片 CG 的关键修复与复用约束](native-movie-playback.md)
- [主线续接停点](mainline-resume.md)
- [电影离线准备与端上读取边界](native-media.md)
- [v64 实机验收](evidence/vita-native-scene-accepted-v64-v1/README.md)
- [离线转换证据（texture 首阶段）](evidence/vita-offline-assets-v1/README.md)
- [已撤回的虚拟 RomFS 候选](evidence/vita-production-romfs-v1/README.md)
- [v64 文档整理运行](evidence/v64-mainline-return-v1/README.md)
- [逐 Draw uniform 生命周期](evidence/vita-uniform-lifetime-v1/README.md)
- [原 shader 离线核对](evidence/vita-original-shader-audit-v1/README.md)
- [v63 回归与撤回](evidence/vita-uniform-path-v1/v63-regression-capture-v1/README.md)
- [场景整合与 v53 模拟器接受](evidence/scene-native-layout-v1/README.md)
- [骨索引误映射](evidence/switch-mod-binding-v1/README.md)

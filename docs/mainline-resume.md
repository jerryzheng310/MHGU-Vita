# 历史记录：从已验收 CG 后端回到原游戏（至 v185）

> **当前续接请看 [原版启动主线交接](mainline-handoff.md)。** 下文保留当时的进度、产物与判断，不是当前操作指南。旧 NVN 翻译路线已撤回。

## 当时的停点

独立 movie05 CG 音画播放已获用户确认，技术基线见 [原片 CG 播放](native-movie-playback.md)。v153 已在原 AVC／AAC HLE 接入显式 EOS flags4 和四个 guest EventType 通知，全量交叉编译／双链接通过，并生成 [主线集成候选 VPK](evidence/vita-mainline-movie-v1/mainline-integration-v153.md)。**候选包未就绪、未实机，不是原 CG→菜单可玩版**；原 game Draw／Present 现仅有 v181 源码检查点（未实机／未接成原版流程）。audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查；菜单 BGM／音效、其它音频协议及原流程未闭合、未实机。原 LMT 已源接；root SPK（rShaderPackage）已源接并在宿主机按字节精确 stage（v182–v184，见下），其它必需类型／完整资源根仍未闭合。Scene64 仍是已验收图形基线。

主线仍使用 `references/MHGURecomp` 的静态 AOT、Switch 语义、直接转换文件与原生 GXM。不恢复 RomFS，不把独立播放器或自制菜单当作原游戏流程。

## 当前源码检查点：v184（仅源码／交叉编译）

源码检查点链：v182 `4010b2b…`（nvnBufferMap：活 buffer→guest 存储指针，原 SPK 加载器取 CPU 地址所需）；v183 `eef8a5c…`（NVN buffer 表 256→32768，覆盖一次 root SPK 加载实测 12,614–18,925 个存活 shaderData buffer；满表仍诚实失败）；v184 `93375a0…`（SPK kind2 profile＋顺序读桥）。三者均 425 对象、0 编译警告；生产／诊断双 VitaSDK 链接 rc0、strong undefined 0。v184 桥：factory 前用 16KiB scratch 全量预验证 SHA，重开后仅对绑定线程／流／epoch 的原 Read（guest `0xD394A8`）供数，借来的原 ARC entry stream 不关不删；末块校验失败→Read 返回 0→原 Load 精确计数校验→factory 0，无 cache 插入。**这是源码与交叉编译检查，不是 PSV 运行、功能或原版流程验收**；v153 后无新 SELF／VPK，候选包未闭合且已被用户否定，不推荐安装。Scene64 与 v16 独立 CG 保留各自原验收，不替代 OriginalGame；“源码存在 CG 接口”不等于原游戏开场已接通。下一正常实机节点仍是原版开场 CG→可操作原版菜单（含 BGM／音效）→选档／建角／进村，整体 0/5。

绘图侧：逐 Draw 用不可变 program；按既定长度校验原着色器内容标识，仅支持已静态审核的 XYUV 顶点／片元组合，未证明其为 GUI 或 Movie，不是全游戏 shader。几何取提交时冻结的原始 F32×4 顶点字节，状态取源固定状态，纹理用实际 payload＋sampler＋swizzle；原 QueueSubmit 走整包预检与真实 GXMDraw／wholeFinish。CmdRec 是基准 HLE 记录格式，不是 NVN 硬件命令；固定范围 opaqueSHA 仅作标识校验，不运行时取指／解码／扫描／编译 shader。Device origin／depth 取源已知默认 0／APIs／frozen16，不靠全零猜默认。

Window／Sync：指定原 RT→GPU 复制到 2 个独立 960×544 显示缓冲→Finish／SetFrameBufNEXT／Wait；1280×720 按比例 960×540 居中 y2，非 CPU resize／自制 UI。源窗口 CopyFinished 与物理 front held 分离，后者保留到下一 latch；无法证明脱离显示时保留资源，release 仅 PARTIAL。Sync 用私有事件／UID0／generation／pins／真实 queue 完成证明；已 signalWait0／QueueWait1，未知 timeout／unsignaled 仍 FATAL。Present 仅支持 crop 0 或 full／interval1；生命周期被 WriteTexels 触碰的 RT 源暂不支持呈现（明确 FATAL），不伪造 CPU／GPU 一致；普通已支持 CPU 上传采样纹理不受此限制。

资源仍硬阻断：cpu-stage-v1 6 LMT／591 source entries／0 complete CPU units／rootReady false／full inactive index，无 active 原 ARC 路径，不新建空 cpu 根假 ready。LMT 已源接；root SPK 已按 kind2 profile 在宿主机 stage（spk-stage-v1：1 成员 58,841,740 B、字节精确＝原严格 inflate 后内容、catalog kind2/flags0、nativeRootReady 仍 false），原加载链已源接（加载器三次 Read 全部精确计数校验，rShaderPackage 的 12,614 个 own 子块经原 nvnBufferInitialize/SetStorage 进入单一共享池，Σalign16(fp)+sl＝56,662,704 B，主＋R5＋own 合计约 115.5 MB，属静态纸面推算非实机验收）。首个 open 链静态追踪已到 resolver 侧：File::Open 本体 raw 0x82b1ec–0x82b553（vtable cell 0x1787c18 slot+0x18；path strcpy this+0x14→去尾分隔符→nn::fs::OpenFile PLT 0x13f04b4，唯一 BL 调用点 0x82b4d0；Open 前两钩子：vtable+0x1c 调用与 GOT 全局函数指针按 path 旁路）；File 类本身满足 stream ABI（Read@base+0x34、Size@base+0x4c），provider 的 stream 参数即已打开的 File。root manager 为单一类（vtable GOT 0x183cc2c→0x1754a98；0x3dedd4 分配构造发布、0x3dee74 为既有对象就地 reset，两者装同一 vtable 同一全局——先前“两枚不同 manager 实例”系 literal 误当 GOT 的误判已撤回），其 CStr 前缀为空基路径＋"resource"/"nativeNX"（即 '\resource'/'\nativeNX'）；按名解析 vptr+0x30→thunk 0x3def38→0xbcad18（名字归一化＋64位哈希 0x7cbdb4＋+0x4034 处 8 向桶表、条目哈希在+0x58），条目在 boot 侧 ARC 迭代时入表、后续查找命中缓存。ARC provider 入口 0xb39f58（vptr 0x1792808 的 slot+0x2c）：经 stream 参数 Read 12B 头（magic ARC\0/ARCS/ARCC、版本 0x11、count u16）并建 count×4 指针组＋count×80 条目表。路径拼装已指令级闭合：loader 0xbcb0d0 以 "%s\\%s.%s"（格式串 0x157ac92）组合前缀（entry flag bit0x10 选 [mgr+0x4024]='\\resource' 或 [mgr+0x4028]='\\nativeNX'）＋资源名（entry+8）＋扩展名（entry vtable+0x1c 结果），经可选 path hook（[mgr+0x3040]）后由 0x82a440 构造 File 并 Open（mode17）→0x82b1ec→nn::fs::OpenFile；'root.arc' 无整串字面量（它是按 名+扩展 拼出的），资产根需求＝按 romfs 镜像的 <前缀>\\<名>.<扩展> 树。boot 侧请求名已部分定位：system\\texture\\* 7 个名字串（sysfont/detail_sysfont/DefaultCube_CM/diaphragm_MM/XfEnvCube/compare_NUKI/luminance，romfs 均为散 .tex 直文件）；root shader ARC 的请求名经平台参数化格式 'sa\\%s\\'（0x157cb78，配 'NX'）＋'root' 构造为 'sa\\NX\\root'（成员名前缀 'sc\\%s\\' 0x157cb78 邻位），路径恰为 nativeNX\\sa\\NX\\root.arc；AppShaderPackage（app_shader\\*.mfx）名字亦在。其余请求名（字体 NullBlack/NullWhite/Gothic 等）未见字面量、疑运行时拼装未证，但对应 romfs 散文件路径已在部署树冒烟中按镜像恒等落地（存在性已证，运行时是否请求仍未证）。loader 后续已证：File::Open(0x82a440 mode17)→流包装 0x838008→entry vtable+0x2c 类型自有加载→File 复位 0x82a4c8；全桥接 ARC 的部署文件只需原 header+table（root.arc 实读 92B），未桥接类型仍需原 payload 或显式 unsupported。完整资源根／统一存储根目录仍是静态启动前置条件，设备上该目录是否存在尚未知，暂无部署证据不等于已发生目录缺失或首次 open 失败。PSV 只读 converted 直接文件，不能 RomFS 镜像／读取原 RomFS／压缩 ARC 假 converted。见 [resolver 提取](evidence/vita-original-consumers-v1/original-manager-resolver-v51/index.json)、[File::Open 与根前缀追踪](evidence/vita-original-consumers-v1/original-root-final-scans-v38-v2/index.json)、[宽域字符串引用](evidence/vita-original-consumers-v1/original-arc-string-refs-wide-v33/index.json)。

证据：[v169](evidence/vita-original-consumers-v1/nvn-draw-state-source-commit-v169/summary.json)、[v171](evidence/vita-original-consumers-v1/nvn-xyuv-geometry-source-commit-v171/summary.json)、[v173](evidence/vita-original-consumers-v1/nvn-texture-layout-source-commit-v173/summary.json)、[v177](evidence/vita-original-consumers-v1/ngr-xyuv-draw-source-commit-v177/summary.json)、[v179](evidence/vita-original-consumers-v1/nvn-gpu-sync-source-commit-v179/summary.json)、[v181](evidence/vita-original-consumers-v1/ngr-window-present-source-commit-v181/summary.json)、[present proof](evidence/vita-original-consumers-v1/ngr-window-present-build-inspect-v181/present-source-and-boundary-proof.json)、[边界 audit](evidence/vita-original-consumers-v1/window-present-boundary-audit-v1/summary.json)；SPK 链：[v182](evidence/vita-original-consumers-v1/nvn-buffer-map-source-commit-v182-v2/summary.json)、[v183](evidence/vita-original-consumers-v1/spk-buffer-capacity-source-commit-v183/summary.json)、[v184](evidence/vita-original-consumers-v1/spk-native-bridge-source-commit-v184/summary.json)、[v184 build](evidence/vita-original-consumers-v1/spk-native-bridge-build-inspect-v184/summary.json)、[绑定映射 v21](evidence/vita-original-consumers-v1/original-nvn-bind-map-v21/index.json)、[own 存储 v22](evidence/vita-original-consumers-v1/original-spk-own-storage-sum-v22/summary.json)、[stage 校验](build/vita-original-consumers-v1/spk-stage-verify-v3/summary.json)。v181 Present 首稿 49918：最初 10 次编辑均成功、共 34 hunks；其中 7 次追加编辑无 fresh GO，无工具 partial／reject。后续独立 review／fresh GO 修正普通 memset 误 lint、Window ABA／Validate／unknown Display deps 与 cpuStale，但不追认为合规，也不等于历史消除。文档代理 85b16 另有 9 次被禁的只读 shell／Python／Git 调用，已审计，记录不改判。见[文档边界审计](evidence/vita-original-consumers-v1/v181-docs-boundary-audit-v1/summary.json)。

## 已落地：v153 EOS／事件通知与集成产物

原 main 静态切片已证明输入 flags0/4，输出消费者对 flags 恰好 4 判断；原 subsdk0 的四事件信号 thunk 正式解析为 `nn::os::SignalEvent`。HLE 对 size0／flags4 登记 caller 原 int64 PTS，视频仅此后真实 EndInput／Stop 排空，全部真实帧 acquire／release 后才发零字节 EOS 协议标记，不补帧；AAC 先交还既有 PCM 后发标记，不杜撰硬件 drain。无尾帧时立即查询 eos_ready 唤醒，标记不占 native 帧槽。

RegisterEvents 读取真实 guest 16B／四 EventType 指针，调用原 guest Signal／Clear；完整保存 Cpu。通知计划在 producer 同一状态锁内 snapshot／pin，锁外 guest_call，逐事件单调 revision 修复旧 Clear 覆盖新 Signal；所有路径最终持锁解 pin。未注册事件的 Stop 仍解除 configuring。v152 编译成功但因事件竞态被复核 BLOCK，原结果保留；v153 修复后静态复核通过。

v153：420 对象、零编译警告，生产／诊断链接 rc0，strong undefined 0，原 gamelib／ABI 不变。生产 ELF 160,037,892 B／`ce2da6b1…`；诊断与 v151 逐字节相同。VPK `build/vita-vpk/mainline-integration-v153/MHGU-Mainline-WIP.vpk` 为 75,954,165 B／`71322c6a…`，TITLE_ID `MHGU00071`，SFO 仅 TITLE／STITLE 改动。见 [构建检查 v2](evidence/vita-mainline-movie-v1/eos-events-build-inspect-v153-v2/summary.json) 与 [包检查](evidence/vita-mainline-movie-v1/mainline-vpk-inspect-v153/summary.json)；v1 检查误将生产专有 anchors 要求用于诊断，脚本失败保留，v2 只纠正该模式区分。

## 历史落点：native AVC v151 与真实 NV12

`src/platform/vita/native_avc.c/h` 保留默认 RGBA open，新增 `open_nv12`：按公开 client 对应的 `PACKED_RASTER20`，实际 coded 960×544、used 783360，Y@0、UV offset 522240、stride 960，visible 960×540 来自 crop。`src/platform/vita/movie_video.c/h` 读取可信目录的 `clip.idx` source metadata 表，按 signed PTS 排序并保留负 PTS／DISCARD／clipEnd；AU 仅由 caller 送；tag=rank+1 匹配历史 accepted 集合、不比当前 Send；4 个真实 native lease 保持排序／queued／external／quarantine；source start 仅 rank0；MV 已有显式 end_input／drain，尚未连 guest EOS。

编译与链接见 [v151 构建检查](evidence/vita-mainline-movie-v1/movie-video-build-inspect-v151/summary.json)：archive `switch-1.4-v151` 420 对象、全部 compilerRc0、零编译警告，gamelib `7a0d2ff5f685605a` 与 `--original-instructions` 不变；生产 ELF `production-native-v151/mhgugame-native.elf` 159,970,516 B、SHA-256 `3c531aac…`，诊断 ELF `diagnostic-scene-v151/mhgugame-native.elf` 19,562,512 B、SHA-256 `88849ce6…`（与 v150 逐字节同）。6 个 native API＋8 个 MV API 只进生产 ELF，诊断未拉入，strong undefined 0，ABI elf32／v7／vfp 各 420；Scene64、shader／renderer／包／旧 CG 与 resources／用户 WIP SHA 不变，无新 VPK、无 device run。6 个改动路径 activeLSP 无 primary，16 条 aux malloc ownership 提示保留未 suppress。HLE 43/44 实际现场保存后按 fresh GO 补 3 个 init，未回滚／重放；原失败记录保留，parseclean 不算编译。

## 原调用点已证：AVC=(1,4,1)，AAC=(4,1,1)

原 Decoder factory 调用点已用正式静态命令复核闭合（非子任务抽检），依据 [factory 数据](evidence/vita-mainline-movie-v1/original-decoder-factory-data-v1/index.json)：MIME 表 `video/avc`→type1、`audio/mp4a-latm`→type4；`video/` 前缀调用 format4，`audio/` 调用 format1；`original-decoder-factory-v2/main-13c0190-13c03b0.asm`、`original-decoder-wrapper-callers-v1/main-13c0a2c.asm`、`main-13c1c78.asm` 与 `original-decoder-callers-v1/main-13c2a08.asm` 均落到 mode1。故本游戏 AVC=(1,4,1)，对原 mode1 实现 polling 方法子集；AAC=(4,1,1)。原 subsdk0 format2 另有 ARGB 分支（不能否认其存在），但本 factory 未选它。

[原视频 ABI v2](evidence/vita-mainline-movie-v1/original-video-abi-v2/index.json) 与 `fn-3445b0.asm` 证明每帧从 24 B records 写出 8 个键：`width`、`height`、`crop-width`、`crop-height`、`nv12-y-stride`、`nv12-uv-stride`、`nv12-y-offset`=0、`nv12-uv-offset`=height×stride。这些只证明静态契约，不能据此声称 PC runtime 自填的 color-format=21 就是原 SDK 值；EOS／flags／Buffer lifecycle 仍要按原调用方接线。

## 已落地：guest Decoder 原 AVC flags0

`src/aot/hle/movie.c` 已不只 AAC：原 AVC `(1,4,1)` flags0 实际走 Configure→Start→Send 真实 guest AU→MV submit→Acquire 4 个逻辑槽（非 native slot）→GetOutputBuffer 两段 bulk copy 裁成 tight NV12（777600；Y 0、UV 518400）→显式 Release；允许未 Get 直接 Release。native 帧持到 Release，native hostptr／UID 绝不写 guest。

- 源身份由 catalog `directory[1024]` 按值从 Extractor 快照到 encoded Media；MV 独立 store／ownership，无共享 timeline 引用图。
- 输出 Data 必须 caller `Buffer.data`(+0x20) 预提供，容量够且 span 合法；own0/1 都允许，成功仅写 offset0／size，不覆盖 data／cap／own，不偷换 borrow 输出。
- decoded NV12 MIME 独立 `video/raw`（0x130）；encoded 仍 `video/avc`；8 keys 规范化真实数据；slot 17 格式成功才 GetBuf。PCM decode 算法／样本未改，GetOutputBuffer 目的地语义按原库 copy 修正；GetOutputBufferSize 对 audio 8192／channel-count<<12、video 777600，second 值 1 不宣称 buffer-count。
- v153 已支持四个 guest EventType 的非 NULL 注册／NULL 解除与原 guest Signal／Clear，非完整通用异步 SDK 等价。AAC Flush 在 SDK reset 前把 held output 置 STATE，空输出仍真实 reset；video Flush 置 STATE。既有 19 槽 AAPCS、guest span、真实 `_Znwj/_ZdlPv`、Buffer 字段与 pending-owner 清理继续复用；GXM 显示提交与 AudioOut 仍需另接，不把独立播放器线程当 guest API。

v153 时点限制：仅 flags0 数据／flags4 零字节 EOS 与 startup rank0；flags2／codec-config、seek、video Flush、原 game GXM 消费者、AudioOut 服务、BGM 菜单资源仍未接；GXM 消费者现仅有 v181 源码检查点，未实机。NV12／EOS／事件 HLE 均无本项目实机验收；公开 FFmpeg client 布局非本项目 hardware 证明。

## 资源类型注册面与 TEX 加载链（静态，未实机）

对 `bl 0x7aedcc`（类型注册 helper，SPK 现场 `0xce28d8` 模板：r0=节点 GOT、r1=类名字符串、调用后 `str [instGot]+8` 为节点 vptr；[注册约定](evidence/vita-original-consumers/v1/original-type-register-convention-v61/spk-register-raw-ce28a0-ce2960.asm)）做机械扫描：该 helper 全镜像共 3205 个调用点（多数属其它模板），其中资源类注册 5 处——rModel `0xb49cd8`／节点 GOT 0x1839354、rMotionList `0xb4a1a8`／0x1839624、rTexture `0xb51cd0`／0x183f6e0、rShaderCache `0xce18bc`／0x1844d7c、rShaderPackage `0xce28d8`／0x1844d78（[v64-v2](evidence/vita-original-consumers/v1/original-rtexture-register-v64-v2/index.json)，v62 系与 v64 off-by-one 失败保留）。rTexture 实例 GOT 0x1844264→addend 0x179371c，其类表以 `0x106c/0x1074/0x107c` 三连 thunk 对齐 LMT/SPK：vptr=0x1793738、**slot+0x2c＝Load＝raw 0xb520f8**（guest 0xd520f8），与 LMT Load 0xb49e78、SPK Load 0xce1fbc 同槽位（[对齐表](evidence/vita-original-consumers/v1/original-type-vtable-align-v70/index.json)、[v72-v2](evidence/vita-original-consumers/v1/original-tex-load-v72-v2/index.json)）。Load 本体是 **DPPH 容器解析器**：magic `0x48504444`("DPPH")、version==1、读取上限 0x80000、count 存 this+0x68、slice 数组 this+0x64；每 slice 读 0x50 B 描述符（0x82710c）＋u32（0x8263f8）＋0x826c38，名字经 CStr::format 0x7c8ce0 生成，slice 对象 96B、vptr=[0x1844268]+8；函数止于 0xb52314，**Load 内无 NVN 调用**——像素上传在后续方法（未追）。Create 走共享模板 `0x7af3c4`（new＋ctor 尾跳转）。结论：ARC 内 TEX 成员＝DPPH 原字节即可由原解析器消费；散文件 TEX 本就经 File::Open 直读，不需要类型桥；桥（Read detour）只对 ARC 内嵌成员有意义，与 SPK 同型。

## 部署树工具已落地并冒烟通过

`tools/mhxx/vita_deploy_tree.py`（提交于本轮）：显式 `--direct`（原字节恒等拷贝＋双读校验，明确非 conversion 宣称）、`--arc-index`（只切原文件前 `12+80*count` 字节，成员类型不在桥接集 {LMT 0x76820d81, SPK 0x02358e1a} 时默认拒绝、`--allow-unbridged` 显式放行并记警告）、`--store`（MRSC 头/128B 行/成员 SHA 校验后恒等复制）；manifest `rootReady:false`、无 ready/active 宣称、exclusive 写出。冒烟运行 `build/vita-original-consumers-v1/deploy-tree-smoke-v1`：`build/vita-deploy-v1` 共 13 文件＝9 直文件 1,853,353 B（boot 系统纹理/字体/VolumeNoise＋AppShaderPackage.mfx）＋root.arc 索引 92 B＋SPK store 58,841,740 B＋manifest；这是宿主 staging，不是设备部署证据，也不是完整资源根（`rootReady:false` 不变）。工具提交收据 `docs/evidence/vita-original-consumers-v1/deploy-tree-tool-commit-v1/summary.json`。

## 下一项：原游戏真实消费者与资源入口

把 v181 已有源码检查点的原 Draw／Present 消费路径接入真实原版流程并做设备验证；补原音频服务剩余链路与真实资源 factory／菜单转换：audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查（[消费源提交](evidence/vita-original-consumers-v1/consumer-source-commits-v154-v2/summary.json)），但菜单 BGM／音效、其它音频协议及原流程未闭合、未实机；原 LMT 已源接，root SPK 已源接并 stage（v182–v184，未实机），完整资源根／首个 open 仍未闭合。不把窗口 RGBA backbuffer 未证关联时强行替换为最近 NV12 帧；不建空 cpu 根假 ready，也不把暂无部署证据写成已发生目录缺失或首次 open 失败。现有 VPK 仅应用户要求保留的集成产物，不推荐当可玩版安装，也不因此逐 bug 请用户测。下一正常实机节点仍为原版开场 CG→可操作原版菜单（含音效），整体 0/5。

## 启动观察包 v185（boot-observe-v1，已交付待实机）

首个**启动链观察**交付包已按 fresh 正式命令产出并过门（[交付说明](evidence/vita-boot-observe-v1/README.md)、[检查](evidence/vita-boot-observe-v1/artifact-inspect-v2/summary.json)）：程序 VPK `build/vita-vpk/boot-observe-v185/MHGU-Boot-Observe.vpk` 76,110,076 B（eboot 216,216,134 B，源码＝v184 提交 `93375a0`，vita 链接源码自此未变；TITLE 改为同长的 `MHGU Vita Boot Observe1`、TITLE_ID `MHGU00071`、旧 TITLE 已不存在）＋资源 ZIP `build/vita-resource-zip/boot-obs-v1/MHGU-BootRes-v1.zip` 60,713,237 B（14 STORED 成员：9 boot 散文件恒等＋root.arc 92 B 索引＋SPK store；ZIP 解到 `ux0:/data/mhxx/data/`）。目标是首次让实机走 rt_boot_start→nn::init→挂载→服务→首次原版 open（root.arc 索引→SPK kind2）→开场 CG；资源面 fail-closed，停在缺资源属预期观察。这是启动链观察包、非可玩版宣称，CG／菜单／音频实机仍 0 验收，以用户实机观察为准。

## 正常交付节点

原版开场 CG → 原版可操作菜单（BGM／按键音效），然后选档 → 建角 → 进村。独立单片验收不把这五项自动标记完成；本轮不加新 probe 包，下一正常实机节点不变。

运行日志每次启动先删除上次文件，再新建本次日志；一次启动只初始化一次，不能每行重复删除。当前修正覆盖 CG 参考入口与 AOT／trace，宿主构建记录保持独立运行目录。

既往 CG 清理已按授权精确清单完成；不自动删除后续失败／旧包／审查记录。继续保留当前 CG 包与资源、v16 最小依据、Scene64、用户原件／WIP；原始清理记录见 [cg-cleanup-result-v1](evidence/vita-first-native-release-v1/cg-cleanup-result-v1/summary.json) 与 [cg-cleanup-verify-v1](evidence/vita-first-native-release-v1/cg-cleanup-verify-v1/summary.json)。

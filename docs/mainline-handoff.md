# 原版启动主线交接：v243 之后

记录时点：本页写入前 HEAD 为 `83b08d4`。**本页是当前续接入口**；[v185 与更早的记录](mainline-resume.md) 已保留，但其中 NVN 命令翻译、旧 VPK 和旧地址判断不是当前路线。工作树中仍有独立的用户 WIP，不应批量暂存或复位。

## 交付门槛与已验收边界

- 下一次正常上机必须有一套匹配的 **VPK + 资源 ZIP**，由原版 `main` 状态机连续显示厂牌／法律屏，播放 `movie00` 原音画，再进入可按键操作、文案／选项／字体／BGM 与音效正确的原版标题。之后才扩到选档、建角、进村。当前原版端到端 **未验收**，不发已知不通的半成品，也不按单个阻塞点发探针包。
- 实机已确认的只有 [Scene64 原资源诊断场景](evidence/vita-native-scene-accepted-v64-v1/README.md)（56 Draw、55 个原 uniform pair）及 [v16 单独 `movie05`](native-movie-playback.md)（1535 帧、2403 音频块）。它们不是原启动链或原 `movie00` 的实机证据。旧 v243 VPK/ZIP 是 CG 桥接之前的未验收 `NOT_READY` 组合，不用于本轮验收。
- 主线复用只读 `references/MHGURecomp`（`c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）的 AArch32 静态 AOT 和原调用协议；不启 `interp.c`、JIT、逐指令分派或 NVN 渲染翻译。Vita 设备以 GXM 渲染，Cg/GXP 由项目自写／离线编译。原游戏输入只从 `references/repacks/switch_pack/updated/` 在宿主侧读取；设备只读 `ux0:/data/mhxx/data` 下转换后的松散文件和索引，不挂原 RomFS、不塞资源进 VPK、不加 `boot_guest.flag`。不得用静态图、独立播放器或另写菜单替代游戏流程。

## 已提交、可复核的检查点

| 接缝 | 源码与证据 | 尚未证明 |
| --- | --- | --- |
| AOT 入口／原 CG | `2ee676b` 生产直接 `rt_boot_start(&paths)`。`4f4c80e` `title_movie_capture/present` 从原 `uMovie` 取 NV12 与四顶点，在 `0xdc05cc → 0xa6a30c` 路径同线程提交。`movie-stores-v2/movie00` / `movie00-media-v2`：原 H.264 6780 AU、AAC 10603 包，960×540、226225000 µs；原 AVC/AAC 和 EOS 事件 ABI 保留。 | `movie00` 实际设备出画／音画同步、与 GUI 同帧及结束转场。 |
| 原 CPU 资源 | `80c4140` MRSC v1（16B 头、128B 行、原 raw80B ARC key，按 SHA 交原厂解析器）。`45b7f8f` 增加 GFD5 `0x2d462600`／GII6 `0x07f768af`：`font_festa`、`button_festa`、`fontIcon` 三原成员逐字节一致。`native-cpu-font-v2` 30 行、29 文件；原 25 行不变；只有 `root.arc` 92B 表索引启用。 | `resident.arc` 有 192 个成员未进入该 store，未激活；两个标题 ARC 也未激活。GFD/GII 尚无端上 Load／字形成功；当前打包 profile 仍按 kind1–4，不可直接拿新 store 出包。 |
| 纹理 | `a98a7ec` 固化多级边界：质量槽来自 BSS 静态指针（GOT `0x1a38d64` → `0x2326ad0`），原低级构造消费的是**原 Tegra span**（HD 5,594,112／351,232 B），与 TTX v2 GXM 链长度不同，所以 native store 只索引 `source_mips==1`，HD 与字体页必须拒绝注入。`d2cb853` / `178ca6e` / `ab7ec47` 接 20 个单级标题 TEX，原 factory 对 exact key，alloc/ctor 原 low；安全 cache alias 只容原 key 末 4B payload offset 不同且完整元数据、SHA 一致。`1f059b6` / `c6d6626` 完整保留三张多级标题源 mip，Vita TTX v2 loader 按整链 SHA、GXM swizzle 与真实 mip 数装载。 | 原 `rTexture` factory 仍拒 `source_mips>1`，不能把多级降为 mip0 或提前加载当作成功；实机 mip 采样未验。resident 10 张 1024²字体页全驻留约 55 MiB CDRAM，必须按页装／按真实生命周期回收。 |
| 原菜单逻辑及输入 | 原 `0x87b544` 按 `this+4` 低字节分派；`0x0f` Press A，`0x11` 主菜单，`0x16` Transfer。`0x87d704…70c` 用 `title+0x600` 和 count 5，原绘制／更新不是 `menu.gui` 的一张标题板。`src/aot/hle/input.c` 对 FullKey `0x28` 提供真实 SceCtrl。 | 标题处理路径、文字／五项及选项行为未上机；不补画或注入选项文案。 |
| 原 REV4 音频 | `3888445` 固定 mode 2：48000 Hz、每 240 帧、140 mix buffers、7 submixes、182 voices、70 fx、1 sink、182 splitters 和 1092 destinations；SDK 算式 `0x1dd000` 非 Switch 实测。`2ebc709` 注册 `audren:u`，按原增量路由、inactive 标志、CMIF out/out/in 和真实事件接 AudioOut MAIN，240 帧 tick 经 FIFO 输出为 128 帧。另有原 `audout:u`。 | 未实测首帧 Update、真实播放和两 MAIN port 共存；pool 目前只做状态确认；Delay 等未支持。Title bank/request、ADPCM 原载荷及原 Opus 散文件尚未完整部署，离线 WAV 仅验源。 |
| 原 GUI 录制与消费 | `47d403c` 起观察器已在生产 Boot 安装，GUI draw 经唯一 present 帧发布（仍无实机证据）。`08827be` 原录制／原排序消费的独立观察器。`628daf7` / `617b2b1` 由实际 SPK key 定位四个 TGUI Texture 2D 组合；`83b08d4` 在原 DrawArrays issue 同步借用期，从实际 root SPK record 读取原矩阵、global、projection、UV、scale/ambient。`9aa0c3a` 修正 `BindProgram` 原 ABI `r0=cmd,r1=program,r2=mask`。`210c681` 核对实际顶点 buffer、原低层纹理和 sampler 槽；`0b51479` 校验精确 IAGUI 及同一录制的实际 sampler 状态；`80d1610` 把 RT0 wire 值与原版 acquire 的窗口 slot 关联；`f47a7c1` 把 blend/color/depth-stencil/polygon/multisample/viewport/scissor 及六个原必需 setter 存为逐录制值回执。 | 值拷贝不是设备 draw、真实 GXM sampler 或 scanout；不能从 `TitleGuiSnapshot` 猜实际状态。回执未接任何 GXM 映射，Glyph、3D/遮罩及 `0xc50290` 仍缺。 |
| GXM Cg/GXP | `ac60834` 固化 `tools/vita/build_title_gui_gxp.py`、`src/platform/vita/shaders/title_gui_2d_{v,f}.cg` 与 `src/platform/vita/title_gui_2d_gxp.h`。SceShaccCg SDK 3.0 编译两轮逐字节一致：VS 532B/default 104B；FS 628B/default 56B。真实 stage flag 是容器 `+0x14` bit0。 | GXP 未在已链接基线引用或注册；尚无 GPU 运行证明。 |

详细格式及原指令索引：[CG](formats/movie-fyuvdecoder.md)、[TEX/TTX](formats/title-texture-store.md)、[字体](formats/title-font-resident.md)、[音频](formats/title-audio-source.md)、[原排序消费](formats/title-gui-consumption.md)、[SPK 与四个 shader 的数学](formats/title-spk-key.md)。

## GXM 后端已接原 present 帧：待实机验证

`8da8f0c` 的 `src/platform/vita/title_frame.[ch]` 提供 `title_frame_enable_gui_2d` 和 `title_frame_draw_gui_2d`，复用 CG 同一 context/patcher/RT 和 per-draw 几何槽；逐 draw ReserveVertex/Fragment 后按反射上传，不重绑 uniform ring，绘制后恢复旧 RGBA/YUV 顶点程序，0 draw 拒绝发布。

`47d403c` 把它接上了原帧边界，**观察器现已在生产 Boot 安装**（`title_gui_capture_install(NULL, title_gui_present_issue_sink, NULL)`，fail-closed：安装被拒不 abort、不伪造成功）。帧写者仍只有一个：`title_movie_present.c` 独家调 `title_frame_begin/end`，在原 present 返回后按已证顺序 begin → GUI 队列 → 可选 movie YUV → end；纯 GUI 帧不分配 YUV staging CDRAM；两支 GUI GXP 首次需要时 enable 一次，失败即 blocked 并保留 owner。帧身份用原一帧排序队列基址 `queue_begin`：present 被原 `[renderer+0x3baf9]!=0` 跳过时队列不发布，下一帧首个 issue 发现 `queue_begin` 变化就整帧 drop 并释放 lease。`264cfe9` 的队列模块逐条校验 RT/viewport/scissor/ColorState/blend/depth-stencil/polygon/sampler/顶点/拓扑，任一不符只跳过该 draw，绝不放宽；`c7538e4` 的 `resolve_low` 把消费期的 `low` 反查回已证 pair 再 `acquire` lease。

这一层仍只是静态、编译与链接证据：**无实机运行、无像素、无 latch 证据**，且尚未打包。判据详见 [GUI 帧 owner](formats/title-gui-frame-owner.md)。

初稿 `2e0331a4-f35d-4d73-940b-496b91d290b3` 的三项父审问题由 `48dbd0ed-cf4d-4885-8af0-a33c9d0d9807` 修复并纳入上述提交：

1. **GXP 长度。** 片元文件／C 数组 628B，GXP `u32@+8` 逻辑 program size 626B；顶元两者均 532B。`sceGxmProgramGetSize()` 以逻辑大小校验，不把末尾对齐误作程序长度。
2. **索引生命周期。** 初稿 GUI 写进 CG 槽第一段，下一帧 YUV 可能读到退化三角形。现在一个 geo 块中有两个 4B 对齐、初始化后不再写的 u16 索引：RGBA/YUV `{0,1,2,0,2,3}`，GUI `{0,1,2,3}`，各 draw 的顶点仍独占 160B 槽。
3. **反射 span。** 按 `resource_index` 的 32-bit float slot 和真实上传量验界；matrix 16、inv_size 2；两种 patched fragment 都核对 56B default block，VS 104B。此处是静态、反射与目标链接证据，并非 GPU 结果。

### 消费数据接入的已知路径与边界

- 原 `0xdbe714 → 0xdbe9c8` 消费；`0xdc0294` 取 R11 命令，`0xdc0150` 是核对过的 DrawArrays LR（真正 **消费侧**）。命令 `+0xc → record → +8 program`；root 由 `[0x1a41b88] → 0x2326afc → manager+0x4313c → root+0x90 → meta`。静态允许 SPK 程序 3688/2952/2550/4035，键、描述表、MFX ID 与 live 重定位一致才取值。消费读以 `record+0xc+4*idx` 的已绑定写入口为准，不能拿录制/排序 key 替代。
- 原 `0xdc1f9c…0xdc21f0` 最后一个 texture descriptor：`word0>>16` 是 low 索引（5／6），`(word0>>6)&0x3ff` 是 sampler 索引（4／5）；`0xdc21b8/bc` 取 `[sampler+0x30]`／`[low+0x34]` 打包成 fragment slot 0 的 handle。`0b51479` 按本次录制已绑定的 sampler 池和当前 descriptor 取值，须匹配 `sampler+0x38`。未知时只令 sampler receipt 无效，不猜 MFX 名称或 GXM 参数。`c7538e4` 的 `title_texture_binding_resolve_low` 已把消费期仅有的 `low` 反查回同一 Load 内已证的 pair（唯一 live entry 才回填，否则 CONFLICT），`264cfe9` 再用它 `acquire` lease，同帧重复 draw 复用同一 lease（BUSY），`title_frame_end` 的 Finish 之后才 `frame_done(quiesced)` 释放并 collect；未发布／被拒帧一律按未 quiesce 处理。
- 原 `0xdc0010/1c` 用 `command+4` 给 `0xdc0e98`（RT/viewport/scissor），`command+8` 给 `0xdc13e0`（blend/channel mask/depth-stencil/polygon）。两处都有缓存：`[sp+0x188]`／`[sp+0x18c]` 命中时整段跳过，miss 时还按容器 key `+0xc`、blend color、stencil ref、polygon bit8 逐项跳过——**没有 bind 不等于默认值**。`f47a7c1` 因此改为直接存原 HLE 已读取的同一份 guest blob：RT0 blend 8B、channel mask 4B、ColorState 4B（byte0 逐 target blend-enable、byte1 logic op、byte2 alpha test）、depth-stencil 8B、polygon 4B、multisample 0x18B，加单数 viewport/scissor 的命名 int 与六个原必需 setter（`SetBlendColor`/`SetAlphaRef`/`SetPolygonOffsetClamp`/`SetDepthClamp`/`SetStencilRef`/`SetStencilMask`/`SetStencilValueMask`，参考 `cmdbuf.c:217-230`）。每特征自带 valid，accepted Begin 与非空 Call/Copy 清空；`valid=0` 是“未知”，不是默认也不是“混合已关”。
- 真正的 `BindColorState` 调用已定位：`0xdbee38 → 0xdc1764 → 0xdc232c`（LR `0xdc2330`，GOT `0x1a41798` → cell `0x1b1fc60`），记录在 `0xdc2314/0xdc2318`；四个 ColorState 对象由 `0xd00d2c…0xd0103c` 初始化，所以 blend-enable/logic/alpha-test **不能**从 blend factors 或文件名推定。证据：`title-gui-draw-color-state-call-chain-v1`、`title-gui-color-state-record-and-wire-v1`、`title-gui-original-effective-color-state-v1`。仍未闭合：原实际写入的字节值需同次录制的 HLE 回执，depth range、复数 viewport/scissor 数组未解码。
- 不能把包括非整 tile 的原裁剪放宽为全屏：viewport `0xdc12cc`、scissor `0xdc13b8` 只在变化时下发，且原裁剪由 `Q+0x58` 的 xmax/ymax 与视口相交得出（bit9 选矩形对），运行期值未证。
- 原 `0xdc11a4…0xdc1200` 把 `color=[[entry+0x10]+0x3c]` 放到 `sp+0x14` 数组，`colorView=[entry+0x14]` 放到 `sp+0x54`；`r2/r3` 分别指这两个数组，`[sp]` 为 depth、`[sp+4]` 为 depthView；`r1` 是实际压紧后的 color 数。`80d1610` 在 LR `0xdc1204` 另存这些 wire 值（含 view 的 0x1C 字节前缀，按 setter 布局记录不解码），并在同一 `g_lock` 段里用 `tex_of` 复核 color/depth 纹理的 guest、lifetime 与 parent。窗口侧只认精确 `0xa6a2e4` BLX（LR `0xa6a2e8`）且 `window=owner+0x4740`、**`sync=owner+0x4700`（非零）**、`out=owner+0x46fc` 的成功 acquire，发单调 token；其它 acquire、QueueAcquire 或匹配 slot 的 present FREE 都清 token。`direct_texture_match=1` 仅当 n=1、wire 有效、consumer scope 与 `cb->recording` 成立、首个 color 与 acquired slot 的纹理 guest/lifetime 相同且 `[low+0x3c]` 等于它。HLE 仍拒非空 view；**它只说明 RT0 texture 指针与窗口 slot 一致，不说明 view 合适、有 copy、已 present 或设备接受**。证据：`title-gui-render-target-wire-v1`、`title-gui-rt-original-object-roots-v1`、`title-gui-frame-original-pool-setup-v1`、`title-gui-begin-and-sampler-proof-v1`。
- 几何 `command+0x10` 是原消费记录，`0xdc0048…0xdc00ec` 绑定的地址必须等于 live NVNbuffer 基址加原偏移。四变体 16 个实际 IA word 前三项 `0x22/0x18025/0x20016`，其余零；stream0 stride 24、divisor 0，对应 `xyz`、按 LE 低到高的 RGBA8 UNORM、`uv`。证据是 MFX runtime layout 转换加原 SPH 映射，而非旧 `title-gui-vertex-color-abi-v2` 的直译（失败原样保留）。`264cfe9` 已按这一布局把 24B 顶点解码为 `xyz`／RGBA8 UNORM（LE 低到高 R,G,B,A，各 /255）／`uv`，拓扑白名单 mode 5→STRIP、6→FAN、7（QUADS，count 恰为 4）→FAN，其余拒绝；实际运行 mode 值仍待设备日志确认。
- `47d403c` 已把 GUI/CG 合到**一个**帧 owner：`title_movie_present.c` 仍是唯一 `SetFrameBuf` 写者，在同线程 exact present LR `0xdc05d0` 之后按原帧内顺序 begin → GUI 队列 → 可选 movie YUV → end，只有有效绘制后才 `EndScene→Finish→SetFrameBuf(NEXTFRAME)→Wait→GetFrameBuf`；失败握住已取得的 GPU/scanout owner，不报已 present。跨帧配对用原一帧队列基址 `queue_begin` 作身份，不用裸指针。仍未证：实机像素、latch、非整屏 scissor、以及 present 被原 `[renderer+0x3baf9]!=0` 跳过时的实际频率。

## 在新会话续接（按优先级）

1. 消费侧取值层与帧 owner 都已接完（`f47a7c1`/`80d1610`/`c7538e4`/`264cfe9`/`47d403c`），观察器已在生产 Boot 安装，但**尚无任何实机证据**。下一步不是继续加判据，而是让这条链真的能在设备上跑起来：先把资源打包闭合（见第 2 条），再出新独占 build 目录的配套 VPK＋资源 ZIP，由用户在实体 PSV 上验厂牌／法律屏→`movie00`→标题菜单；日志里要能区分“观察器未安装”“issue 被哪一条判据拒”“lease/GXP/title_frame 哪一步失败”，以便一次实机就把阻塞点定位到具体判据，而不是逐个发探针包。非整 tile 裁剪若被实机证明必需，再实现精确语义，不放宽为全屏。
2. 继续原资源：多级 TEX 按 `a98a7ec` 的合同**只能**走原 offset 表＋原 Tegra span 或独立 GXM 接缝，native store 继续只收 `source_mips==1`；`rTexture+0xe4` 是 depth、`+0xe8` 是原尺寸移位＋首级跳过数，非 mipCount，且质量槽运行值未证。把 resident/font atlas 和 glyph 进原 GPU 消费链，接 bank/request，优先原 `sdk opus_decode`，不生造 UI/音频信号。`resident.arc`/`warning_eng.arc`/`title_eng.arc` 及所需散文件必须全部有已审核支持路径才激活，不能让 `catalogWritten` 冒充整套资源 ready。
3. 主线正常节点互相依赖，不只完成一个 bug 就打包。准备新独占 build/ 目录，出**配套** VPK＋资源 ZIP；验原厂牌/法律画面、`movie00` 音画及 transition、标题文字/五项/按键/音效，再继续选档／建角／进村。失败证据保留，未验收一律不写通过。

## 已完成的正式构建与复现入口

- `build/native-title-v243/title-gui-install-v1/`：最近的正式全归档／双链接，包含到 `47d403c` 的完整 GUI 消费→发布链。**433 个 ARM 对象**（新增 `title_gui_present.c`）、`GAMELIB_ID 6e1647509944eb7e`，生产和诊断均无强未定义符号；生产服务表保留 `audren:u`，`title_gui_capture_install`、GUI 队列、`title_frame_enable_gui_2d` 与**两支 GUI GXP 数组现已进入生产 ELF**。生产 ELF 160389396B，SHA-256 `edc6c9391ecac9013ad77f5a2763c947df4a20b9be4c794f72f510b2674135b4`；Scene64 ELF 19549784B，`fa2ba84961a693ee8ff00fc97bed8d83015d27534e2812c9e08f8a170ba141d6`，与上版逐字节一致（诊断场景不链这些对象）。
- 命令与结果在 `build/native-title-v243/evidence/title-gui-install-{archive,production-link,scene64-link,inspect}-v1/`；此前各层基线 `title-gui-present-v1`、`title-binding-low-resolve-v1`、`title-gui-fixed-state-v1`、`title-gui-ia-sampler-v1`、`title-gui-frame-v1`；REV4 与字体验证在 `title-rev4-font-{archive,production-link,scene64-link,link-inspect}-v1/`。GXP 在 `title-gui-2d-gxp-v3`、`title-gui-2d-gxp-inspect-v3`，字体在 `title-font-mrsc-stage-v2`、`title-font-mrsc-inspect-v2`、`title-font-mrsc-arm-v1`。这些都不是设备运行证据。
- 重建从 `tools/vita/gen_game.py archive/link` 进入；已有 `build/native-title-v243/generated/` 经 pinned 原 `gen.py` 产生 main/sdk 307/74 chunks。正式命令由父会话用 `python3 -B tools/mhxx/evidence_run.py --out <fresh> -- ...`，传 `/usr/local/vitasdk`、`/usr/bin/clang`、项目局部 newlib `build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8`、局部 `lz4==4.4.5` 的 `PYTHONPATH=$PWD/build/vita-aot-deps/python-v1`，不设超时，不重用失败目录。GXP replay 使用 `/root/test/WineVita/toolchains/shacc_host.py`，工具源码和生成头在正常 Git 跟踪位置。
- 编辑已有文件前先按实际磁盘字节／SHA/mtime 建快照；本轮 `mainline-handoff-before-v1` 保存 `title_frame` 草稿与文档原样。用户的原件、`references/`、`debug/`、暂停代码及其它 WIP 不删不回滚。精确范围单项提交，作者 `JerryZheng <501950452@qq.com>`；禁止清理旧失败或整树暂存。运行日志按每进程首次写入先删旧、再建新；构建 evidence 不套用日志删除规则。

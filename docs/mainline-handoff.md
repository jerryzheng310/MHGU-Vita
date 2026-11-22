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
| 纹理 | `d2cb853` / `178ca6e` / `ab7ec47` 接 20 个单级标题 TEX，原 factory 对 exact key，alloc/ctor 原 low；安全 cache alias 只容原 key 末 4B payload offset 不同且完整元数据、SHA 一致。`1f059b6` / `c6d6626` 完整保留三张多级标题源 mip，Vita TTX v2 loader 按整链 SHA、GXM swizzle 与真实 mip 数装载。 | 原 `rTexture` factory 仍拒 `source_mips>1`，不能把多级降为 mip0 或提前加载当作成功；实机 mip 采样未验。resident 10 张 1024²字体页全驻留约 55 MiB CDRAM，必须按页装／按真实生命周期回收。 |
| 原菜单逻辑及输入 | 原 `0x87b544` 按 `this+4` 低字节分派；`0x0f` Press A，`0x11` 主菜单，`0x16` Transfer。`0x87d704…70c` 用 `title+0x600` 和 count 5，原绘制／更新不是 `menu.gui` 的一张标题板。`src/aot/hle/input.c` 对 FullKey `0x28` 提供真实 SceCtrl。 | 标题处理路径、文字／五项及选项行为未上机；不补画或注入选项文案。 |
| 原 REV4 音频 | `3888445` 固定 mode 2：48000 Hz、每 240 帧、140 mix buffers、7 submixes、182 voices、70 fx、1 sink、182 splitters 和 1092 destinations；SDK 算式 `0x1dd000` 非 Switch 实测。`2ebc709` 注册 `audren:u`，按原增量路由、inactive 标志、CMIF out/out/in 和真实事件接 AudioOut MAIN，240 帧 tick 经 FIFO 输出为 128 帧。另有原 `audout:u`。 | 未实测首帧 Update、真实播放和两 MAIN port 共存；pool 目前只做状态确认；Delay 等未支持。Title bank/request、ADPCM 原载荷及原 Opus 散文件尚未完整部署，离线 WAV 仅验源。 |
| 原 GUI 录制与消费 | `08827be` 原录制／原排序消费的独立观察器，生产未安装。`628daf7` / `617b2b1` 由实际 SPK key 定位四个 TGUI Texture 2D 组合；`83b08d4` 在原 DrawArrays issue 同步借用期，从实际 root SPK record 读取原矩阵、global、projection、UV、scale/ambient。`9aa0c3a` 修正 `BindProgram` 原 ABI `r0=cmd,r1=program,r2=mask`。`210c681` 核对实际顶点 buffer、原低层纹理和 sampler 槽；`0b51479` 校验精确 IAGUI 及同一录制的实际 sampler 状态。 | 值拷贝不是设备 draw、真实 GXM sampler 或 scanout；不能从 `TitleGuiSnapshot` 猜实际状态。Glyph、Polygon/Blend/Dev、3D/遮罩及 `0xc50290` 仍缺。 |
| GXM Cg/GXP | `ac60834` 固化 `tools/vita/build_title_gui_gxp.py`、`src/platform/vita/shaders/title_gui_2d_{v,f}.cg` 与 `src/platform/vita/title_gui_2d_gxp.h`。SceShaccCg SDK 3.0 编译两轮逐字节一致：VS 532B/default 104B；FS 628B/default 56B。真实 stage flag 是容器 `+0x14` bit0。 | GXP 未在已链接基线引用或注册；尚无 GPU 运行证明。 |

详细格式及原指令索引：[CG](formats/movie-fyuvdecoder.md)、[TEX/TTX](formats/title-texture-store.md)、[字体](formats/title-font-resident.md)、[音频](formats/title-audio-source.md)、[原排序消费](formats/title-gui-consumption.md)、[SPK 与四个 shader 的数学](formats/title-spk-key.md)。

## GXM 后端已链接：待接原 draw caller

`8da8f0c` 的 `src/platform/vita/title_frame.[ch]` 提供可选 `title_frame_enable_gui_2d` 和 `title_frame_draw_gui_2d`，复用 CG 同一 context/patcher/RT 和 per-draw 几何槽。逐 draw ReserveVertex/Fragment 后按反射上传，不重绑 uniform ring；绘制后恢复旧 RGBA/YUV 顶点程序。只接 caller 证实的全屏／tile 对齐 clip、OPAQUE 或精确 SRC_ALPHA 两类固定混合、原始 strip/fan。0 draw 拒绝发布。该 API 已完成生产链接但目前没有原游戏 caller，未注册两支 GUI GXP，不能宣称设备已经出画。

初稿 `2e0331a4-f35d-4d73-940b-496b91d290b3` 的三项父审问题由 `48dbd0ed-cf4d-4885-8af0-a33c9d0d9807` 修复并纳入上述提交：

1. **GXP 长度。** 片元文件／C 数组 628B，GXP `u32@+8` 逻辑 program size 626B；顶元两者均 532B。`sceGxmProgramGetSize()` 以逻辑大小校验，不把末尾对齐误作程序长度。
2. **索引生命周期。** 初稿 GUI 写进 CG 槽第一段，下一帧 YUV 可能读到退化三角形。现在一个 geo 块中有两个 4B 对齐、初始化后不再写的 u16 索引：RGBA/YUV `{0,1,2,0,2,3}`，GUI `{0,1,2,3}`，各 draw 的顶点仍独占 160B 槽。
3. **反射 span。** 按 `resource_index` 的 32-bit float slot 和真实上传量验界；matrix 16、inv_size 2；两种 patched fragment 都核对 56B default block，VS 104B。此处是静态、反射与目标链接证据，并非 GPU 结果。

### 消费数据接入的已知路径与边界

- 原 `0xdbe714 → 0xdbe9c8` 消费；`0xdc0294` 取 R11 命令，`0xdc0150` 是核对过的 DrawArrays LR（真正 **消费侧**）。命令 `+0xc → record → +8 program`；root 由 `[0x1a41b88] → 0x2326afc → manager+0x4313c → root+0x90 → meta`。静态允许 SPK 程序 3688/2952/2550/4035，键、描述表、MFX ID 与 live 重定位一致才取值。消费读以 `record+0xc+4*idx` 的已绑定写入口为准，不能拿录制/排序 key 替代。
- 原 `0xdc1f9c…0xdc21f0` 最后一个 texture descriptor：`word0>>16` 是 low 索引（5／6），`(word0>>6)&0x3ff` 是 sampler 索引（4／5）；`0xdc21b8/bc` 取 `[sampler+0x30]`／`[low+0x34]` 打包成 fragment slot 0 的 handle。`0b51479` 按本次录制已绑定的 sampler 池和当前 descriptor 取值，须匹配 `sampler+0x38`。未知时只令 sampler receipt 无效，不猜 MFX 名称或 GXM 参数。下一步从原 low 的有效身份取得 `title_texture_binding` lease，同一帧重复用同一 lease，真实 `Finish` 后才释放／collect。
- 原 `0xdc0010/1c` 用 `command+4` 给 `0xdc0e98`，`command+8` 给 `0xdc13e0`。后者把 state block `+0x48` 的 RT0 blend 交给 `BindBlendState`，`+0x40` 交 channel mask。Blend enable／logic op／alpha test 还要核对原有效 ColorState，不能只盯 blend factors 或 GUI selector。viewport/scissor/RT 都有缓存、变化才下发；viewport `0xdc12cc`、scissor `0xdc13b8`、RT `0xdc1200`。实际消费栈的 `sp+0x180` cache 可提供 viewport/clip 已生效边界：viewport 四端点 `+0x74...0x80`，scissor `+0x84...0x90`；应核对同次消费的命令与 cache，或观察 exact HLE 调用并有作用域地跟踪。不能把包括非整 tile 的原裁剪放宽为全屏。
- 原 `0xdc11a4…0xdc1200` 把 `color=[[entry+0x10]+0x3c]` 放到 `sp+0x14` 数组，`colorView=[entry+0x14]` 放到 `sp+0x54`；`r2/r3` 分别指这两个数组，`[sp]` 为 depth、`[sp+4]` 为 depthView。`low+0x3c` 是 texture 指针，与 `0xa69f40…0xa6a030` 的窗口纹理初始化一致。`r1` 计实际压紧后的 color 数，不是原状态 flags 的低三位原样。HLE 仍拒非空 view；目前未证明 RT0 等于当次 acquire 的窗口纹理，不能把所有 kind0 当 scanout。证据在 `title-gui-render-target-wire-v1`、`title-gui-rt-original-object-roots-v1`。
- 几何 `command+0x10` 是原消费记录，`0xdc0048…0xdc00ec` 绑定的地址必须等于 live NVNbuffer 基址加原偏移。四变体 16 个实际 IA word 前三项 `0x22/0x18025/0x20016`，其余零；stream0 stride 24、divisor 0，对应 `xyz`、按 LE 低到高的 RGBA8 UNORM、`uv`。证据是 MFX runtime layout 转换加原 SPH 映射，而非旧 `title-gui-vertex-color-abi-v2` 的直译（失败原样保留）。源码收原始顶点值，尚无 Vita caller。
- 现 `title_movie_present.c` 只在同线程 CPU 快照且 exact present LR `0xdc05d0` 准备一帧，不能额外建 GUI 进程／线程抢 `SetFrameBuf`。要将 GUI/CG 合到**一个**经核对的帧 epoch/颜色目标/线程，按原消费顺序发 GXM draw；只有有效绘制后才 `EndScene→Finish→SetFrameBuf(NEXTFRAME)→Wait→GetFrameBuf`。失败握住已取得的 GPU/scanout owner，不报已 present；合并命令没有可靠身份时不做跨帧指针配对。

## 在新会话续接（按优先级）

1. 接消费侧实际 geometry/texture/sampler/RT0/固定态与统一帧边界，再调用上述 GXM API。在确认需要精确像素 clip 时实现原边界，不用整 tile 放宽。尤其验证 CG 先画／GUI 后画及反序，不能出现两个显示写者或跨帧借用。编译／链接与实机 GPU 内容／latch 分开记。
2. 继续原资源：接 TEX 真实质量槽选级（`0xd51550/0xd51718`）及 source mip 下标；`rTexture+0xe4` 是 depth、`+0xe8` 是原尺寸移位＋首级跳过数，非 mipCount。把 resident/font atlas 和 glyph 进原 GPU 消费链，接 bank/request，优先原 `sdk opus_decode`，不生造 UI/音频信号。`resident.arc`/`warning_eng.arc`/`title_eng.arc` 及所需散文件必须全部有已审核支持路径才激活，不能让 `catalogWritten` 冒充整套资源 ready。
3. 主线正常节点互相依赖，不只完成一个 bug 就打包。准备新独占 build/ 目录，出**配套** VPK＋资源 ZIP；验原厂牌/法律画面、`movie00` 音画及 transition、标题文字/五项/按键/音效，再继续选档／建角／进村。失败证据保留，未验收一律不写通过。

## 已完成的正式构建与复现入口

- `build/native-title-v243/title-gui-ia-sampler-v1/`：最近的正式全归档／双链接，包含 `0b51479` IAGUI/sampler 检查。432 个 ARM 对象、`GAMELIB_ID 6e1647509944eb7e`，生产和诊断均无强未定义符号；生产服务表保留 `audren:u`。生产 ELF 160376252B，SHA-256 `ff2eba9fa561f46d98db24369d1136f9a29058df34edaf09e9983871306be732`；Scene64 ELF 19549784B，`fa2ba84961a693ee8ff00fc97bed8d83015d27534e2812c9e08f8a170ba141d6`，与上版逐字节一致。GUI GXP 仍未引用，未接生产 caller。
- 命令与结果在 `build/native-title-v243/evidence/title-gui-ia-sampler-{archive,production-link,scene64-link,inspect}-v1/`；上一 GXM frame 基线 `title-gui-frame-v1`；此前 REV4 与字体验证在 `title-rev4-font-{archive,production-link,scene64-link,link-inspect}-v1/`。GXP 在 `title-gui-2d-gxp-v3`、`title-gui-2d-gxp-inspect-v3`，字体在 `title-font-mrsc-stage-v2`、`title-font-mrsc-inspect-v2`、`title-font-mrsc-arm-v1`。这些都不是设备运行证据。
- 重建从 `tools/vita/gen_game.py archive/link` 进入；已有 `build/native-title-v243/generated/` 经 pinned 原 `gen.py` 产生 main/sdk 307/74 chunks。正式命令由父会话用 `python3 -B tools/mhxx/evidence_run.py --out <fresh> -- ...`，传 `/usr/local/vitasdk`、`/usr/bin/clang`、项目局部 newlib `build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8`、局部 `lz4==4.4.5` 的 `PYTHONPATH=$PWD/build/vita-aot-deps/python-v1`，不设超时，不重用失败目录。GXP replay 使用 `/root/test/WineVita/toolchains/shacc_host.py`，工具源码和生成头在正常 Git 跟踪位置。
- 编辑已有文件前先按实际磁盘字节／SHA/mtime 建快照；本轮 `mainline-handoff-before-v1` 保存 `title_frame` 草稿与文档原样。用户的原件、`references/`、`debug/`、暂停代码及其它 WIP 不删不回滚。精确范围单项提交，作者 `JerryZheng <501950452@qq.com>`；禁止清理旧失败或整树暂存。运行日志按每进程首次写入先删旧、再建新；构建 evidence 不套用日志删除规则。

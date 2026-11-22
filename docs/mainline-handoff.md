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
| 原 GUI 录制与消费 | `08827be` 原录制／原排序消费的独立观察器，生产未安装。`628daf7` / `617b2b1` 由实际 SPK key 定位四个 TGUI Texture 2D 组合；`83b08d4` 在原 DrawArrays issue 同步借用期，从实际 root SPK record 读取原矩阵、global、projection、UV、scale/ambient。`9aa0c3a` 修正 `BindProgram` 原 ABI `r0=cmd,r1=program,r2=mask`。 | 值拷贝不是设备 draw 或已匹配的纹理、scanout；不能从 `TitleGuiSnapshot` 猜实际状态。Glyph、Polygon/Blend/Dev、3D/遮罩及 `0xc50290` 仍缺。 |
| GXM Cg/GXP | `ac60834` 固化 `tools/vita/build_title_gui_gxp.py`、`src/platform/vita/shaders/title_gui_2d_{v,f}.cg` 与 `src/platform/vita/title_gui_2d_gxp.h`。SceShaccCg SDK 3.0 编译两轮逐字节一致：VS 532B/default 104B；FS 628B/default 56B。真实 stage flag 是容器 `+0x14` bit0。 | GXP 未在已链接基线引用或注册；尚无 GPU 运行证明。 |

详细格式及原指令索引：[CG](formats/movie-fyuvdecoder.md)、[TEX/TTX](formats/title-texture-store.md)、[字体](formats/title-font-resident.md)、[音频](formats/title-audio-source.md)、[原排序消费](formats/title-gui-consumption.md)、[SPK 与四个 shader 的数学](formats/title-spk-key.md)。

## 手头正在接的 GXM 后端：先修审查项再接 caller

子任务 `2e0331a4-f35d-4d73-940b-496b91d290b3` 改动仅 `src/platform/vita/title_frame.[ch]`，**记录时未提交**。原意是可选 `title_frame_enable_gui_2d` 加 `title_frame_draw_gui_2d`，在 CG 现有的同一 context/patcher/RT 和 per-draw 几何槽上绑定 GUI program。逐 draw ReserveVertex/Fragment 后按反射上传，不重绑 uniform ring；退回旧 RGBA/YUV 顶点程序。当前只接 caller 证实的 full/tile-aligned clip、OPAQUE 或精确 SRC_ALPHA 两类固定混合、原始 strip/fan。0 draw 拒绝发布。子任务的严格 ARM 对象通过，不表示运行可用。

父会话接手审查发现以下源码修复仍待做：

1. **GXP 长度口径不一致。** 片元实际文件与 C 数组为 628B，但 GXP `u32@+8` 声明逻辑 program size 为 626B，末尾是文件对齐；顶元两者均为 532B。`title_frame_enable_gui_2d` 用 `sceGxmProgramGetSize()` 硬比 628，按现有 SDK 包格式／辅助实现会拒绝项目自己的片元 GXP。区分逻辑 size 与容器存储长度；不能仅看文件长度。
2. **GUI/CG 共用索引槽有跨帧污染。** `tf_init_geometry_indices` 只在 init 填 `{0,1,2,0,2,3}`，GUI 改了同槽的前 4 个 u16 为 `{0,1,2,3}`。下一帧同位置若是 RGBA/YUV，旧路径不重写，就可能读 `{0,1,2,3,2,3}`，第二个三角形退化。必须使索引不可变／相互隔离，或每条路径都在本次自己的槽重写完整列表，完成前不能覆盖 GPU 正在用的数据。
3. **反射 span 的单位。** GXP `resource_index`、default block 相应大小都应按 32-bit float slot；对本组合，matrix 要检查连续 16，inv_size 要检查 2，而不是用 `elements*ceil(components/4)` 算 vec4 数。按真实上传量核验两种 patched fragment；不因 `-Werror` 通过而跳过。

### 消费数据接入的已知路径与边界

- 原 `0xdbe714 → 0xdbe9c8` 消费；`0xdc0294` 取 R11 命令，`0xdc0150` 是核对过的 DrawArrays LR（真正 **消费侧**）。命令 `+0xc → record → +8 program`；root 由 `[0x1a41b88] → 0x2326afc → manager+0x4313c → root+0x90 → meta`。静态允许 SPK 程序 3688/2952/2550/4035，键、描述表、MFX ID 与 live 重定位一致才取值。消费读以 `record+0xc+4*idx` 的已绑定写入口为准，不能拿录制/排序 key 替代。
- 原 `0xdc1f9c…0xdc21f0` 的最后一个 texture descriptor：`word0>>16` 是记录中的 low 纹理索引（5／6），`(word0>>6)&0x3ff` 是 sampler 记录索引（4／5）。原 `0xdc21b8/bc` 分别取 `[sampler+0x30]`／`[low+0x34]` 组 source handle；仅看到某个文件名、MFX sampler 枚举或最近一次绑定不够。下一步按原记录、low 的有效生命周期验证 `title_texture_binding` lease，同一帧重复用同一有效 lease，真实 `Finish` 之后再释放／collect。
- 原 `0xdc0010/1c` 用 `command+4` 给 `0xdc0e98`，`command+8` 给 `0xdc13e0`。后者把 state block `+0x48` 的 RT0 blend 交给 `BindBlendState`，`+0x40` 交 channel mask。Blend enable／logic op／alpha test 还要核对原有效 ColorState，不能只盯 blend factors 或 GUI selector。viewport/scissor/RT 都有缓存、变化才下发；viewport `0xdc12cc`、scissor `0xdc13b8`、RT `0xdc1200`。实际消费栈的 `sp+0x180` cache 可提供 viewport/clip 已生效边界：viewport 四端点 `+0x74...0x80`，scissor `+0x84...0x90`；应核对同次消费的命令与 cache，或观察 exact HLE 调用并有作用域地跟踪。不能把包括非整 tile 的原裁剪放宽为全屏。
- `nvnCommandBufferSetRenderTargets` 现拒绝非空 TextureView；这不是标题没有 RT 的证据。要核原有效 RT0、view/mip/layer、与本帧 present 源的关系、原窗口坐标／depth及拒绝语义，不默认所有 kind0 都画到 scanout。几何 `command+0x10` 是原消费顶点记录，`0xdc0048…0xdc00ec` 绑定 stream；可复用现有 `NvnCmdBuf` 已核验的顶点源范围／IA 状态，但不能根据录制时 quad 镜像或未解析的 `IAGUI` raw word 猜 RGB／归一化。`title-gui-vertex-color-abi-v2` 的 raw 格式直译断言失败，原记录保留，尚需核原发布的实际 IA。
- 现 `title_movie_present.c` 只在同线程 CPU 快照且 exact present LR `0xdc05d0` 准备一帧，不能额外建 GUI 进程／线程抢 `SetFrameBuf`。要将 GUI/CG 合到**一个**经核对的帧 epoch/颜色目标/线程，按原消费顺序发 GXM draw；只有有效绘制后才 `EndScene→Finish→SetFrameBuf(NEXTFRAME)→Wait→GetFrameBuf`。失败握住已取得的 GPU/scanout owner，不报已 present；合并命令没有可靠身份时不做跨帧指针配对。

## 在新会话续接（按优先级）

1. 完成上述 `title_frame` P0 检查与严格 ARM 编译，做受限源码提交；接消费侧 real geometry/texture/sampler/RT0/固定态与统一帧边界。在确认需要精确像素 clip 时实现原边界，不用整 tile 放宽。尤其验证 CG 先画／GUI 后画及反序，不能出现两个显示写者或跨帧借用。编译／链接与实机 GPU 内容／latch 分开记。
2. 继续原资源：接 TEX 真实质量槽选级（`0xd51550/0xd51718`）及 source mip 下标；`rTexture+0xe4` 是 depth、`+0xe8` 是原尺寸移位＋首级跳过数，非 mipCount。把 resident/font atlas 和 glyph 进原 GPU 消费链，接 bank/request，优先原 `sdk opus_decode`，不生造 UI/音频信号。`resident.arc`/`warning_eng.arc`/`title_eng.arc` 及所需散文件必须全部有已审核支持路径才激活，不能让 `catalogWritten` 冒充整套资源 ready。
3. 主线正常节点互相依赖，不只完成一个 bug 就打包。准备新独占 build/ 目录，出**配套** VPK＋资源 ZIP；验原厂牌/法律画面、`movie00` 音画及 transition、标题文字/五项/按键/音效，再继续选档／建角／进村。失败证据保留，未验收一律不写通过。

## 已完成的正式构建与复现入口

- `build/native-title-v243/title-rev4-font-v1/` 是本文记录时最近的正式全归档／双链接，**早于** `83b08d4` 的消费取值与 `title_frame` 草稿。432 个 ARM 对象、`GAMELIB_ID 6e1647509944eb7e`，生产无 strong U，`audren:u` 在生产服务表。生产 ELF 160370748B，SHA-256 `daae32aa07aba604eaa4a73564f41a14b6b3279b28561d55b7878b41dca17c82`；Scene64 ELF 19549784B，`fa2ba84961a693ee8ff00fc97bed8d83015d27534e2812c9e08f8a170ba141d6`，与上一基线逐字节相同。
- 命令原文与结果在 `build/native-title-v243/evidence/title-rev4-font-{archive,production-link,scene64-link,link-inspect}-v1/`。另外 `title-gui-live-uniform-arm-v1` 是 `83b08d4` 局部严格对象；GXP 在 `title-gui-2d-gxp-v3`、`title-gui-2d-gxp-inspect-v3`，字体在 `title-font-mrsc-stage-v2`、`title-font-mrsc-inspect-v2`、`title-font-mrsc-arm-v1`。这些都不是设备运行证据。
- 重建从 `tools/vita/gen_game.py archive/link` 进入；已有 `build/native-title-v243/generated/` 经 pinned 原 `gen.py` 产生 main/sdk 307/74 chunks。正式命令由父会话用 `python3 -B tools/mhxx/evidence_run.py --out <fresh> -- ...`，传 `/usr/local/vitasdk`、`/usr/bin/clang`、项目局部 newlib `build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8`、局部 `lz4==4.4.5` 的 `PYTHONPATH=$PWD/build/vita-aot-deps/python-v1`，不设超时，不重用失败目录。GXP replay 使用 `/root/test/WineVita/toolchains/shacc_host.py`，工具源码和生成头在正常 Git 跟踪位置。
- 编辑已有文件前先按实际磁盘字节／SHA/mtime 建快照；本轮 `mainline-handoff-before-v1` 保存 `title_frame` 草稿与文档原样。用户的原件、`references/`、`debug/`、暂停代码及其它 WIP 不删不回滚。精确范围单项提交，作者 `JerryZheng <501950452@qq.com>`；禁止清理旧失败或整树暂存。运行日志按每进程首次写入先删旧、再建新；构建 evidence 不套用日志删除规则。

# 标题用字体：resident 资源与原加载器

原输入是 MHGU 1.4.0 Switch `nativeNX/loc/arc/resident.arc`；不以成员名猜别名或根据当前文案裁剪字形。本次 census 为 **197 个成员、95 类**，其中 14 个 TEX 并非全部字体。`font_festa_00_HQ`…`_09_HQ` 一共 **10 页**，每页 1024² RGBA8、完整 11 级；其余四个 resident TEX 是单级。10 页全链若同时驻留，每页 256 KiB 对齐时共需 55 MiB CDRAM，不应为了启动预载全部。原 `GUI\\02_common\\font\\button_festa` 的 GFD 不是第 11 个 font_festa 页。

| 原表 slot | 类与主载荷 | 长度 | 已核边界 |
|---:|---|---:|---|
| 10 | `rGUIFont` `0x2d462600`，`font_festa` | 429,662 | `GFD\0/0x00010f06`；+0x18 页数 10；n0=21,478，n1=0，n2=3；nameLen=29；body=0x66 |
| 12 | `rGUIFont`，`button_festa` | 1,496 | 同版本，+0x18 页数 1；n0=70，n1=0，n2=1；nameLen=31；body=0x60 |
| 13 | `rGUIIconInfo` `0x07f768af`，`fontIcon` | 870 | `GII\0/0x00010000`，+8=69；strBytes=578；s=0x120 |

## GFD（kind 5，type `0x2d462600`）

只接受 `GFD\0` / version `0x00010f06`，且 `+8` 的 shape flags 必须为 0、`+0x18` 的 pages 必须在 `[1,10]`。固定头为 `0x38`；`n0=@0x1c`、`n1=@0x20` 是两个 20B record count，`n2=@0x24` 是头后 4B entries 的数量。`s=0x38+4*n2` 处读 u32 `nameLen`（不含 NUL），紧跟原 `e.name` 的 ASCII+NUL；`body=s+4+nameLen+1`。必须 `body+20*(n0+n1)==len(payload)`，所有读取完整有界，payload 非空，原字节不改。`font_festa`：n0=21,478、n1=0、n2=3、s=0x44、nameLen=29、body=0x66；`button_festa`：n0=70、n1=0、n2=1、s=0x3c、nameLen=31、body=0x60。host 只检查这些界限，不解释任何 glyph record。

## GII（kind 6，type `0x07f768af`）

只接受 `GII\0` / version `0x00010000`，且 `+8` 的 n>0。`s=12+4*n`，在 s 处读 u32 `strBytes`；必须 `s+4+strBytes==len(payload)`。尾部是 n 条非空、NUL 结尾的串，且没有额外 tail。`fontIcon`：n=69、strBytes=578、s=0x120、len=870。host 不解释 key code 或文案。

## 当前集成范围

- `native_cpu_resources.py` 把 kind 5/6 作为原字节 staged 到 `members/<sha256>.cpu`，每个 payload cap 1 MiB；catalog 仍是 MRSC v1 的 16B header / 128B row / 原 80B key，kind 1..4 四个旧 profile 不变；每行按 kind/type/原 raw80B key/declared/SHA exact，GFD/GII 逐记录按上述界限确定性拒绝。
- `native_cpu_store` 增加 kind 5/6 profile（type `0x2d462600`/`0x07f768af`，1 MiB cap），旧 profile 不动。
- `native_resources` 只把这两个 type hash 接到现有 small `MtMemoryStream` factory 分支，调用原 generic DTI/Load；不构造 `rGUIFont`/`rGUIIconInfo`、不更新 guest layout、不写资源路由、不改 TEX/Sound；原 LR/ownership/refusal 语义保持。
- metadata 的 `residentReadiness.ready` 固定为 false；有 unsupported entry 或 GFD/GII 任一 profile 缺失时不会标 ready，即使 shape eligible 也只是 staged CPU bytes。没有激活 ARC，也没有绘画。

原 `main` guest 地址保持不变。`rGUIFont` DTI `0x1994d84` 的 +0x08 创建 `0xd81384`；构造实际实例 vptr `0x1994d10`，+0x2c 的 Load 是 `0xd814b8`。它包装传入 stream 后读原 GFD magic 和版本，通过 `0xa2710c` 等原读函数填表。分页状态机 `0xd82704` 等待加载；`0xd82850` 使用原 `%s_%02d%s` 组名，`0xd8287c` 取 rTexture DTI GOT `0x1a3f6e0 → 0x23255d0`，`0xd82880` 调原资源解析器虚槽 +0x30（最后参数为 2）。页引用仍由原资源系统解析，不用字幕名、字符串或现成图替代原表。`rGUIIconInfo` 的 raw DTI 首地址见 `0xd8371c`；`0xd82e7c` 构造实际 vptr `0x1994d98`，+0x2c Load `0xd83024`，使用同一类原 stream 读取 GII 头和分段内容（`0xd83054`、`0xd83108`）。

## glyph 走的是 TGPUParticle pipeline（不是已接的 TGUI Texture 2D）

字形绘制入口 `0xd9488c`。它写的 technique 与 IA 已静态核实：

- `0xd94b74/0xd94b80/0xd94bbc` 把 `ctx+0x1d8` 写成 `0x5f420b1a`：高 20 位是 `~crc32("TGPUParticle")&0xfffff = 0x5f420`，低 12 位是 MFX 记录 `0xb1a`。对比已接的 2D 路径写的是 `0xd7376b18`（TGUI），**两者在 `title_gui_capture` 的第一道门就分岁**。
- `0xd94be8/0xd94bf0/0xd94c68` 把 stage override 0（`ctx+0x1c8`）写成 `0x77562053` = `IAGPUParticle`（名字 ID `0x53`，高 20 位 `0x77562`）；`0xd94bb8 bfc r7,#8,#8` 清 `ctx+0x168` bits8..15 使 variant=0，对应 `VS_GpuParticle`（记录 `0x9ad`）／`PS_GpuParticle`（`0x9b1`），无 GS。
- filter index `0x11/0x13/0x15` **不进 key**：`0xa7ff48 ldr r4,[r3,#0x164]!` + `0xa7ff60 bfi r4,r1,#0,#5` + `0xa7ff64 stm` 只把它存进 `ctx+0x164` 低 5 位；`0xa7ff78 add r3,r7,r1,lsl #4` 用它选 `[ctx+0x1e0]+f*16` 的四个 texture-low 指针（`+0x18/+0x1c/+0x20/+0x24`，各再取 `[p+0x204]→[0]`），并在 `0xa82760` 选 primitive 分支。三个 filter 的 SPK key 完全相同。
- 多纹理时 `0xa800f0 bl 0xa8487c` 绑到 `ctx+0xac..0xb8`、`ctx+0x1e4/0x1e8`，并在 `0xa84cd0` 用每个纹理 `[low+0x20]>>20` 的 4 bit 拼 `ctx+0x170`——**这个字进入 key**，而它取决于运行期绑定的纹理。

**完整 SPK key 静态算不出**：有序 word 向量前缀是 `77562000, [ctx+0x170], cb561000, efed7000`（`0xdda124` 构键，`0xdda144 bfc`/`0xdda168 bfi`/`0xdda19c str`）；flags=0 时得 `lo:hi = d8a75f61:34da59c2`（bucket 3937，**不命中**），16 位 flags 全试也 0 命中。缺的是 `[ctx+0x170]`、`ctx+0x1cc/0x1d0/0x1d4` 的非零 override，以及依赖记录 word1（`[ctx+0x204+idx*8+4]`）。可重跑：`python3 -B tools/mhxx/inspect_title_spk.py --spk build/native-title-v243/native-cpu/members/7dea1d84f3e64d1a79df8f7a4d7bdf063643e996de6cfab95e7c5d782f8b795e.cpu --key-words 0x77562000 0 0xcb561000 0xefed7000`。IA 键 `0x77562000` 在 root SPK 里的候选 program 只有 `{547,731,1118,2120,2500,4551,5027,6240}`。

**几何与缓冲**：glyph 在 `0xd95f84 blx [entry+0x20]` 调 per-entry 方法产生几何；`0xa826fc`／`0xa82760`（调用点 `0xd96078/0xd960a8`）只是 technique/geometry flush（`0xa82720` 取 `[ctx+0x10]+(ctx+0x1d8&0xfff)*8`，`0xa82734 bl 0xa7a8a0`，`0xa827bc` 读 `[ctx+0x1e8]`）。IA 是 `IAGPUParticle` 的 8 个 source triple（运行期合并为 5 个 element）；`0xd96014/0xd9606c` 分别写 `ctx+0x124`（VB）与 `ctx+0x14c`（IB），**IB 每 glyph 是 5×u16 `{i,i+1,i+2,i+3,0xffff}`**（带 primitive restart），所以它不是 2D 路径的 4顶点/24B/无索引形态。VB 基址不在批记录 E 里：经 [ctx+0xcc]→[+0x14] 取得，stride 0x20 写 ctx+0x134；E/P 的生产者与数据合同见 [title-spk-key.md](title-spk-key.md) 的「E/P 批记录的生产者」。

**uniform**：`0xd94990 bl 0xa85804` 只在 CPU 算深度；2D 的 CB 写入器 `0x742aa0` 不被 glyph 调用。glyph 走 `0xa80108` → `0xa806d8 bl 0xa7a8a0`、`0xa808a8 bl 0xa86cbc`（按 8B binding desc 拷 uniform）、`0xa808b0 bl 0xa82760`。CB 具名与原写入者已静态核实：CBGPUParticleTex 由 glyph 内联 `0xd9519c…0xd95260` 从批记录 E／图集对象 P 填 48B，CBViewProjection 矩阵由唯一发射点 `0xb6bf7c` 写（0xb0–0xc8 静态不可定），PS c3 推断为 CBHDRFactor；见 [title-spk-key.md](title-spk-key.md) 的「glyph CB 的原写入者」。

**消费侧与 2D 共用同一队列**：glyph 经 `0xa83f74` 把 `{sort_key,cmd}` 写 `[ctx+0x3c]+ctx+0x40*8`（`0xa84154..0xa84194`），最终同样走 `0xdbe9c8` 排序与 `0xdc014c`（LR `0xdc0150`）。因此现有 `title_gui_capture` 会先因 `ctx+0x1d8 != 0xd7376b18`／selector≠1 就拒掉 glyph；即使放宽，也会因 program 不在 `{3688,2952,2550,4035}`、IA 16 word 非 IAGUI 布局、以及 24B/96B 顶点与 `vb_size` 不符而拒。要支持 glyph 必须新增一套**独立于 2D 白名单**的观察点（`0xa83f74` 或 `0xd9488c`）、technique/IA/variant 接受、真实 key 解析、粒子 IA/stride/顶点与 CB、四纹理槽身份。

### IAGPUParticle 的运行期 IA 布局（静态已推完）

MFX 记录偏移 `0x4c8c`（头 w3 = `0x530000`），名字 ID 是 `0x53` = `IAGPUParticle`；`0x52` 是 `IATextureBlend`。8 个 source triple 经 `0xd02c48` 分组后合并为 **5 个 runtime element**（四个相邻 U16 合并为一项），stride = **32**，stream0 divisor=0，stream1..3 = `0/0`：

| byte offset | source elem | NVN format | 参考语义（`vulkan/exec.c` `vertex_format`） | packed word |
|---:|---|---|---|---|
| 0 | `0x61` | `0x22` | R32G32B32_SFLOAT | `0x22` |
| 12 | `0xc008a` | `0x25` | R8G8B8A8_UNORM | `0x18025` |
| 16 | `0x100084` | `0x2c` | R16G16B16A16_UINT | `0x2002c` |
| 24 | `0x180045` | `0x13` | R16G16_SNORM | `0x30013` |
| 28 | `0x1c0021` | `0x0a` | R32_SFLOAT | `0x3800a` |

16 个 attribute word = 上表 5 个 + 11 个 0。source triples 依次是 `(1,3,0) (14,1,12) (4,1,16) (4,1,18) (4,1,20) (4,1,22) (5,2,24) (1,1,28)`；type1/14 走 `0xd03214`/`0xd032d4` 写者，type4/5 走公共 `0xd030d8`（count4 在 `0xd03108` 置 `r6=0x80`，count2 置 `0x40`）；二段 format 写者 `0xddc5bc` 族分别写 `0x22/0x25/0x2c/0x13/0x0a`。无未证 case。注意这与 IAGUI 的 `{0x22,0x18025,0x20016,0…}` **不同**：stride 32 而非 24，且多了 `0x2002c/0x30013/0x3800a` 三项。

### glyph 的 draw 入口是 DrawElementsBaseVertex（不是 DrawArrays）

- glyph/particle 回调 `0xdb71dc` 逐字写 IB `{i,i+1,i+2,i+3,0xffff}`（`0xdb72fc`/`0xdb7320`），并调 `0xa8454c` 建 **command kind 1**（`0xa8476c bfi …#0x10,#4`）。
- 消费侧 kind1 → `0xdbf1a8`；flush 在 `0xdbf734 blx r6`（LR `0xdbf738`）或合并路径 `0xdc039c blx r7`（LR `0xdc03a0`），GOT `0x1a41810` → cell `0x1b1fcd8` = `nvnCommandBufferDrawElementsBaseVertex`。普通 `DrawElements`（cell `0x1b1fcd4`，GOT `0x1a4180c`）在该 consumer 中**从未装载**。
- 命令体：`+0xc` mode、`+0x10` IB record、`+0x14` count、`+0x18` first index、`+0x1c` baseVertex；IB 地址 = `BufferGetAddress([+0x10]→+0x28→+0x20) + ([+0x18]<<1)`，indexType=1（u16），baseVertex 走栈第三参。
- 易误认的邻居：`0xdc0168/0xdc018c` 分支实际是 **CopyTextureToTexture**（GOT `0x1a418bc` → cell `0x1b1fd84`，LR `0xdc0190`），不是 draw。

因此 glyph 观察点不能沿用 `0xdc0150`（DrawArrays LR），必须是 `0xdbf738`／`0xdc03a0`，且需要索引缓冲与 primitive restart（`0xffff`）语义——本项目 HLE 目前既无索引解码也无 restart 处理。

### glyph 观察接缝（已安装、无渲染）

`src/aot/include/title_glyph_capture.h`＋`src/aot/hle/title_glyph_capture.c` 已按上述两个 LR 装上**纯观察器**：无 fnhook（观察点就是既有 `nvnCommandBufferDrawElementsBaseVertex` 入口，LR 门在 nvn.c），boot 只开计数/限频日志门（失败仅 LOG NOTREADY，boot 继续）。它不写 guest、不调 GXM、不建对象、不解索引、不做 restart、不渲染，也不改该入口的 RET/tally/span 行为；2D 接受路径与 `0xdc0150` 接缝逐字不变。

- **命令体寄存器（反汇编已证，按 LR 选定，不猜）**：`0xdbf738` 用 **r11**——`0xdbf6dc ldr r0,[r11,#0xc]`／`0xdbf6e0 ldr r1,[r11,#0x10]`／`0xdbf714 ldr r2,[r11,#0x18]`／`0xdbf70c ldr r3,[r11,#0x1c]` 在同一直线块内读 +0xc/+0x10/+0x18/+0x1c 且不写 r11，块内 `0xdbf704 blx` 也按 AAPCS 保留 r11；`0xdc03a0` 用 **r6**——`0xdc02b4 ldr r0,[r6,#0xc]` 取 mode，`0xdc0344/0xdc0354/0xdc0368/0xdc0370` 读 `[r6+0x18]/[r6+0x10]/[r6+0x1c]/[r6+0x18]`。那里**不能**用 r11：`0xdc0294 ldr fp,[r5,#4]` 已把 r11 换成打破合并的下一条记录（`0xdc02a0/0xdc02a4` 先 `eor`+`tst #0xf0000` 比两者 word0 的 kind 位、`0xdc02c0..0xdc0324` 再逐字段比 `+0xc/+0x10/+8/+4/+0x1c/+0x18`，正说明 r6 与 r11 是同型、不同批的两条记录）。两者都走 nvn.c 的 `command+0x10 → +0 → record+0x20` 流 0 源链，即 VB 侧；glyph 自己取 IB 用的是同一 map 的 `+0x28`。
- **记录字段**（前 4 条＋每 64 条一行）：`lr/cmd/mode/type/count/baseVertex/ib`，`state.valid/recording/recording_failed`、program guest、`attrib_count` 与前 5 个 IA packed word、stream0 stride/divisor、`vb_base/vb_source_size/vb_resolved[0]`、`sampler.valid`，行尾附计数器快照。
- **计数口径**：按 LR（flush/merged/其它）、按 mode 的定长直方图（超出桶数归入 other 桶）、按 recording 是否干净（`recording!=0 && recording_failed==0`）、按 IA 是否**精确**等于 IAGPUParticle（前 5 word `{0x22,0x18025,0x2002c,0x30013,0x3800a}` ＋ 其余 11 word 为 0 ＋ stream0 stride==32）。这四项只是**分类标签**，不设任何门：不匹配也照样记录，观察器从不拒绝或丢弃 draw。日志在自己那把只保护计数器的锁释放之后才发，绝不在 NVN `g_lock` 内。
- **仍缺什么**：本接缝只给身份与数值证据，仍**不**给出 CB 值 dump（CBGPUParticleTex／CBViewProjection／PS `c3[0x0]` 的实际内容与具名）、**不**给出 glyph 派发者 LR（`0xdb71dc`→glyph 的 vtable 运行期指针链仍未证）、也**不**定案完整 SPK key／最终 program 与 **PS bank 具名**。这些留给自写 GXP 前的一次实机定案；本观察器的限频记录就是那次定案的输入。

### 候选 program 与 CB 具名（完整 key 仍未定）

IA 键 `0x77562000` 的 8 个候选全部 `+0xc=0x401002`，但**没有一个** `+8 == 0x01000004`（与 2D 四变体不同，不能沿用那组判据）：

| program | `+8` | `+0x44` | VS/PS 下标 | 特征 |
|---:|---|---:|---|---|
| 547 | `0x800002` | 5 | `0x223/0x223` | 最小 VS，无 BlendFog |
| 6240 | `0x800002` | 5 | `0x1860/0x1858` | 与 547 同 desc，代码不同 |
| 731 / 2120 / 2500 | `0xc00003` | 6 | `0x2db/0x848/0x9c4` | 多一个 `CBFog` |
| 4551 / 5027 | `0xc00003` | 6 | `0x11c7/0x13a3` | 多一个 `CBFog` |
| 1118 | `0xc01004` | 7 | `0x45e/0x45e` | VS 也 `TEXS=1`，`tFogTableVTF` |

SASS 最小判读：8 个 PS 均 `TEXS=1`、`FMUL_cbuf=3` 并有颜色乘算。可能性排序 **547 ≈ 6240 > 731/2120/2500/4551/5027 > 1118**；547 与 6240 仅凭 SASS 无法区分，必须拿到完整 key。

CB 具名已由 `tools/mhxx/spk_cb_identity.py` 复核（`title-spk-glyph-cb-identity-v1`，父会话抽查 `title-glyph-cb-parent-spot-v1`）：547/6240 共用 record `+4=1250`／`+0x40=2156`／`+0x44=5`，desc 文件 `0x7565c`、ID 文件 `0x79d9c`；项表为 `CBGPUParticleTex(48B,0x2f6)`、`CBViewProjection(432B,0x16f)`、`CBHDRFactor(16B,0x177)`、`SSLinear(4B,0x17b)`、`tBaseMap(0x33c)`。731 的 desc/ID 为 `0x7591c`/`0x7a280`，n=6，在 ord2 插入 `CBFog(80B,0x215)`。loader `0xee25ac…0xee25dc` 对全部 6311 条 record 无条件把 `+4`×8、`+0x40`×4 转成 metadata 相对偏移，不测 `+8/+0xc`，所以 `0x800002` 下反查路径与 2D 相同。VS bank 由长度唯一可行：547/6240 `c3=CBGPUParticleTex`、`c4=CBViewProjection`；731 `c5=CBFog`。**PS `c3[0x0]` 具名仍未证**（stage-local 序数，候选 CBHDRFactor 或共享 CB）。

**静态不可判定与建议断点**：完整 key 与最终 program；`0xdb71dc` 到 glyph 的静态指针链（vtable 运行期填充）；实际 primitive mode；live desc 槽是否非空；CB 内容。建议断点：`0xee1ba4` 返回读 program；`0xa8454c` 入口读 `ctx/r3/count`；`0xdbf734` 读 `fp+0xc/0x10/0x14/0x18/0x1c` 与 IB 的 64 位地址；`0xa808a8` 读 r1 绑定块与 `[r1+8]` 的 desc 指针/计数；`0xa86cf8` 逐条读 desc w0。四槽资源身份仍需读 `[ctx+0x1e0]` 表（填写点 `0xa7beac`←`0xa7bdd4` arg1←`0xd8a99c`，资源名未定位）。

## 图集链已接（静态／链接，未实机）

`0xd82704` 分页状态机（调用者 LR `0xda1e14`）把一页 `font_festa` 搬进 `rGUIFont` 自建的动态图集（`[font+0x78][slot]`，由 `0xd0804c(0x210,0x10)` 加 `0xd09098` 以 `count=1/src=0` 构造——与本项目单级无像素 ABI 同形）。这两步在本项目里原先都是 NVN 协议 no-op，现已接通：

- **下载**（页侧 map flags=0 的 `nvnTextureInvalidateTexels` ＋ `nvnTextureReadTexelsStrided`，`src/aot/hle/nvn.c` 的 texel 小节）：受审守卫 = `texture == low+0x40` 且 `[low] == 0x19914a8` 且 `[low+0x34] == [low+0x3c] == texture`（`0xd08b74/0xd08bb0/0xd08bb4` 写这两个字，消费侧 `0xdc21bc` 读 `+0x34` ⇒ 上传面＝采样面）、`low+0x28 == 0x7`（RGBA8）、region 恰为该 low 自身的 `{0,0,0,W,H,1}` level0、宽 ≤ 1024 且 64 整除行字节、并且 `[low+0x14]` **恰好等于**按 (宽, 高, `low+0x22` bits8..15 级) 算出的 Tegra block-linear 总长（`nvn.c:1049/1067` 既有算术；1024² 的 10／11 级正好是 `title-texture-store.md` 实测的 5,593,600／5,594,112，紧排列不是）。存储基址用 map 助手自己的规则 `[low+0x18]?[low+0x18]:[low+0x1c4]`（`0xd0acd8`／`0xd0ab24`）；解码逐 GOB（64 B × 8 行）一次读完、按 `SWIZZLE_TABLE` 放四个 16 B sector，与 `tools/mhxx/tex_blocklinear.py` 的 `block_offset` 逐纹素一致，`bh` 取 `nvn_level_bytes` 同一级的 block height，所以走到的字节与被校验的总长是同一套。目的 stride 取 `ARG(4)`（`ReadTexels` 隐含紧 stride 宽×4，即 `0xd0ab54` 的每纹素 pitch），目的 span 必须可写。
- **上传**（图集侧 map flags=1 的 commit `0xd82974/0xd82be8` → `0xd0ad48 nvnTextureWriteTexels` ＋ `0xd0ad68 nvnTextureFlushTexels`）：同一条守卫外加图集 `count == 1`；读图集自身的线性 staging（stride = 宽×4，就是 `0xd0ad48` 两侧共用的每纹素 pitch，也是原逐行 memcpy 用的 stride——这同时是该 buffer 为线性的证明），转 GXM swizzle（`tools/mhxx/tex_gxm.py block_index` 的 Morton＋band 排列，RGBA8 为 1×1 纹素块）写进自持 CDRAM（256 KiB 对齐），建 `sceGxmTextureInitSwizzled(A8B8G8R8, mipCount=1)` 描述符，并在 **WriteTexels 返回前**登记 `guest_low → 描述符＋info`（原序要求：font 更新 pass 在 glyph draw 之前）。表／查找 API 在 `src/platform/vita/title_font_atlas.[ch]`，与 `title_texture_binding` 的 TTX 单级绑定互相独立（后者语义未动）。旧一代只在本帧 GPU Finish 后由 `title_font_atlas_collect(true)` 释放，调用点是 `title_movie_present.c` 里已经驱动 GUI release/collect 的两处；**没有帧 owner 时保留不释放**。格式／尺寸／越界一律 fail-closed ＋计数。
- `0xd82bd4` 不是上传：它只到 `nvnMemoryPoolFlushMappedRange(low+0x1c0, [low+0x14])`，cache 维护；`nvnTextureWriteTexels` 的第 4 参也不可信——`0xd0ad48` 只传 3 个寄存器，`data` 是调用者 r3 的残值，只入日志、永不解引用。

**仍开放**（本节不声称已出画）：完整 SPK key 与设备帧实际选中哪个候选、PS bank 编号的具名，以及图集 low `+0x1e/+0x20/+0x22/+0x28` 的运行期实际值（守卫完全来自 low 自身字段，实机若给不同布局会落入 fail-closed 计数）；`low+0x18`／`low+0x1c4` 何者被原构造实际填充也靠同一条尺寸等式接受或拒绝。图集链证据只到静态与链接：`build/native-title-v243/evidence/font-atlas-chain-{compile-probe,archive,production-link,scene64-link,inspect}-v1`（首次跑通）与同名 `-v2`/`-v3`（审查修正后的最终代码：`collect` 在未证明 Finish 时返回 OK 而不计 RETAINED、互斥锁失败返回 `LOCK`＋真 rc；`-v3` 与工作树逐字节一致，inspect 断言了 manifest 里的源 SHA 相同），未跑设备。

## glyph 渲染已接（静态／链接，未实机）

上一节的图集链现在有了消费者。`title_glyph_capture` 不再是纯观察器：两个受审 LR（`0xdbf738` 的 flush 站点与 `0xdc03a0` 的合并站点）在原有计数之外多了一个 issue sink，由 `boot.c` 在 guest 线程存在之前注册到 `title_gui_present`。

- **只渲染受审的两者**：draw 时解析 live SPK program index，仅 `547`／`6240` 进入渲染；同一 IA 键的其余六个候选（731／1118／2120／2500／4551／5027，见 [title-spk-key.md](title-spk-key.md) 的家族表）只计数不渲染；不在八条之列的 program 另计拒绝。身份链、三个 CB（48/432/16 B，只校验本程序真正读到的浮点是否有限）、VB/IB 跨度与 baseVertex 全部 fail-closed，解析失败一律计数，绝不猜一笔 draw。纹理一面走消费侧 `0xdc1f9c` 的通用索引空间（`w0>>16` = low 槽、`(w0>>6)&0x3ff` = sampler 槽，从 `record+0xc` 直接解引用，不掩码不边界）取 low，再要求 `[low] == 0x19914a8` 并且 `title_font_atlas_lookup(low)` 命中——查不到就是计数，所以错的数组不可能错着纹理出画；sampler 一律取该 draw 的 live receipt（本程真正采样的是它，不是那个与本程序 CB 槽重叠的槽位）。
- **同帧、同队列、原消费序**：glyph 与 2D quad 进 `title_gui_present` 的**同一个有序队列**，入队顺序就是原消费顺序，帧排水时按 entry 类型分派 `title_frame_draw_gui_2d` 或 `title_frame_draw_glyph`；2D 的判定规则、溢出规则与所有 2D 计数器一字未改，glyph 有自己的上限与自己的计数器，一笔被拒的 glyph 只跳过自己。
- **CPU 侧拆开 primitive restart**：GXM 没有 restart，所以 `title_frame_draw_glyph` 在 CPU 上按 `0xffff` 切 IB，**每段必须恰好四个索引**且结尾是分隔符，再把每个 quad 以 stride-32 逐字节复制展开成三角形列 `{0,1,2, 0,2,3}`；三个常量块逐字上传（VS 48 B `CBGPUParticleTex` + 432 B `CBViewProjection`，PS 16 B `CBHDRFactor`），blend/clip 取该 draw 记录的 fixed receipt，staging 沿用既有 GUI slot 契约。
- **自写 GXP 一对覆盖两者**：`tools/vita/build_title_glyph_gxp.py` + `src/platform/vita/shaders/title_glyph_{v,f}.cg` → `src/platform/vita/title_glyph_gxp.h`；两轮离线编译逐字节相同（VS 1100 B／default 480 B，FS 352 B／default 16 B），原因是共享 VS 钉死的 varying 使 547 与 6240 的 PS 在本项目路径上语义恒等。

**仍未证**：任何设备／视觉／原流程验收——真实 GXM 是否出画、设备帧实际选中的 program、CB 实值、图集内容、运行时 mode 字与 sampler 值。本轮证据（最终代码）：`build/native-title-v243/evidence/glyph-render-gxp-build-a-v3`／`-b-v3`（两轮逐字节相同）与 `glyph-render-{archive,production-link,scene64-link,inspect}-v2`（首次跑通为同名 `-v1`）、最终代码的编译探针 `glyph-render-compile-probe-v3`；生产 ELF 160,492,956 B／`a6450d11c46fa42402491da3a639ae991617108198ee86dc31c591d49d306fd0`，Scene64 ELF SHA 仍为 `fa2ba849…41d6`，两支 ELF 均无 strong undefined，未跑设备。

本文件只描述主机转换与源码接缝，不声称字体已可加载、菜单文字已出画或 resident 整体已满足游戏。原解析器接入、字体多级选页、glyph draw 与菜单文字仍是端上待办；多级 TEX 与字体页运行期内容的两个硬冲突见 [title-texture-store.md](title-texture-store.md) 的“多级 TEX”小节。证据：`build/native-title-v243/evidence/{title-font-resident-cpu-schema-v1,title-font-original-loader-identity,title-font-original-page-resolver,title-font-original-page-resolver-dti,title-original-mip-header-shape,title-font-factory-payload-bounds-v1,title-font-predictive-shape-v1}/`。

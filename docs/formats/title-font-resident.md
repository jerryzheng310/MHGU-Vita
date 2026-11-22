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
- `0xd94be8/0xd94bf0/0xd94c68` 把 stage override 0（`ctx+0x1c8`）写成 `0x77562053` = `IAGPUParticle`（MFX 记录 `0x53`，高 20 位 `0x77562`）；`0xd94bb8 bfc r7,#8,#8` 清 `ctx+0x168` bits8..15 使 variant=0，对应 `VS_GpuParticle`（记录 `0x9ad`）／`PS_GpuParticle`（`0x9b1`），无 GS。
- filter index `0x11/0x13/0x15` **不进 key**：`0xa7ff48 ldr r4,[r3,#0x164]!` + `0xa7ff60 bfi r4,r1,#0,#5` + `0xa7ff64 stm` 只把它存进 `ctx+0x164` 低 5 位；`0xa7ff78 add r3,r7,r1,lsl #4` 用它选 `[ctx+0x1e0]+f*16` 的四个 texture-low 指针（`+0x18/+0x1c/+0x20/+0x24`，各再取 `[p+0x204]→[0]`），并在 `0xa82760` 选 primitive 分支。三个 filter 的 SPK key 完全相同。
- 多纹理时 `0xa800f0 bl 0xa8487c` 绑到 `ctx+0xac..0xb8`、`ctx+0x1e4/0x1e8`，并在 `0xa84cd0` 用每个纹理 `[low+0x20]>>20` 的 4 bit 拼 `ctx+0x170`——**这个字进入 key**，而它取决于运行期绑定的纹理。

**完整 SPK key 静态算不出**：有序 word 向量前缀是 `77562000, [ctx+0x170], cb561000, efed7000`（`0xdda124` 构键，`0xdda144 bfc`/`0xdda168 bfi`/`0xdda19c str`）；flags=0 时得 `lo:hi = d8a75f61:34da59c2`（bucket 3937，**不命中**），16 位 flags 全试也 0 命中。缺的是 `[ctx+0x170]`、`ctx+0x1cc/0x1d0/0x1d4` 的非零 override，以及依赖记录 word1（`[ctx+0x204+idx*8+4]`）。可重跑：`python3 -B tools/mhxx/inspect_title_spk.py --spk build/native-title-v243/native-cpu/members/7dea1d84f3e64d1a79df8f7a4d7bdf063643e996de6cfab95e7c5d782f8b795e.cpu --key-words 0x77562000 0 0xcb561000 0xefed7000`。IA 键 `0x77562000` 在 root SPK 里的候选 program 只有 `{547,731,1118,2120,2500,4551,5027,6240}`。

**几何与缓冲**：glyph 在 `0xd95f84 blx [entry+0x20]` 调 per-entry 方法产生几何；`0xa826fc`／`0xa82760`（调用点 `0xd96078/0xd960a8`）只是 technique/geometry flush（`0xa82720` 取 `[ctx+0x10]+(ctx+0x1d8&0xfff)*8`，`0xa82734 bl 0xa7a8a0`，`0xa827bc` 读 `[ctx+0x1e8]`）。IA 是 `IAGPUParticle` 的 8 个元素；`0xd96014/0xd9606c` 分别写 `ctx+0x124`（VB）与 `ctx+0x14c`（IB），**IB 每 glyph 是 5×u16 `{i,i+1,i+2,i+3,0xffff}`**（带 primitive restart），所以它不是 2D 路径的 4顶点/24B/无索引形态。

**uniform**：`0xd94990 bl 0xa85804` 只在 CPU 算深度；2D 的 CB 写入器 `0x742aa0` 不被 glyph 调用。glyph 走 `0xa80108` → `0xa806d8 bl 0xa7a8a0`、`0xa808a8 bl 0xa86cbc`（按 8B binding desc 拷 uniform）、`0xa808b0 bl 0xa82760`；具体 CB 名必须先命中 program 才能反查。

**消费侧与 2D 共用同一队列**：glyph 经 `0xa83f74` 把 `{sort_key,cmd}` 写 `[ctx+0x3c]+ctx+0x40*8`（`0xa84154..0xa84194`），最终同样走 `0xdbe9c8` 排序与 `0xdc014c`（LR `0xdc0150`）。因此现有 `title_gui_capture` 会先因 `ctx+0x1d8 != 0xd7376b18`／selector≠1 就拒掉 glyph；即使放宽，也会因 program 不在 `{3688,2952,2550,4035}`、IA 16 word 非 IAGUI 布局、以及 24B/96B 顶点与 `vb_size` 不符而拒。要支持 glyph 必须新增一套**独立于 2D 白名单**的观察点（`0xa83f74` 或 `0xd9488c`）、technique/IA/variant 接受、真实 key 解析、粒子 IA/stride/顶点与 CB、四纹理槽身份。

**静态不可判定**：完整 key（缺上述运行期值）；`IAGPUParticle` 每元素的 format/offset/stride（可用与 IAGUI 相同的方法静态推：读 MFX 记录 `0x53` 的元素三元组，再过 `0xd02c48` 分组 + `0xd03070` 写入器）；四槽资源身份（需读 `[ctx+0x1e0]` 表，其填写点 `0xa7beac`←`0xa7bdd4` arg1←`0xd8a99c`，资源名未定位）；glyph CB 名与内容。

本文件只描述主机转换与源码接缝，不声称字体已可加载、菜单文字已出画或 resident 整体已满足游戏。原解析器接入、字体多级选页、glyph draw 与菜单文字仍是端上待办；多级 TEX 与字体页运行期内容的两个硬冲突见 [title-texture-store.md](title-texture-store.md) 的“多级 TEX”小节。证据：`build/native-title-v243/evidence/{title-font-resident-cpu-schema-v1,title-font-original-loader-identity,title-font-original-page-resolver,title-font-original-page-resolver-dti,title-original-mip-header-shape,title-font-factory-payload-bounds-v1,title-font-predictive-shape-v1}/`。

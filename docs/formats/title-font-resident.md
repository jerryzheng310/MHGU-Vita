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

## glyph 走的是另一条 pipeline（不是已接的 TGUI Texture 2D）

字形绘制入口 `0xd9488c`，在 `0xd94a84` 调 `0xa7ff38(ctx, r8, 0)`，`r8 ∈ {0x11, 0x13, 0x15}`；`0xa7ff38` 把这个 filter index 写到 `ctx+0x164`，并从 `ctx+0x1e0` 的四个槽（`+0x18/+0x1c/+0x20/+0x24`，各再取 `+0x204`）取纹理。顶点仍由 `0xa826fc`／`0xa82760` 写（调用点 `0xd96078/0xd960a8`），矩阵经 `0xa85804`（调用点 `0xd94990`），每批缓冲是 `[ctx+0x124]`／`[ctx+0x14c]`。

这**不是**已经接通的 TGUI Texture 2D 四变体（那条路的特征是 `0xc4fdc8` 写 `ctx+0x1d8=0xd7376b18`、`0xc4fd88` 读 selector 1、`0xc4feb4` 录制）。因此 glyph 的 IA 布局、uniform 绑定与实际 SPK program 必须按该 filter index 另行核实，不能沿用 `docs/formats/title-spk-key.md` 的四个已证变体，也不能沿用 `title_gui_present` 的判据。这是一项独立的待办任务。

本文件只描述主机转换与源码接缝，不声称字体已可加载、菜单文字已出画或 resident 整体已满足游戏。原解析器接入、字体多级选页、glyph draw 与菜单文字仍是端上待办；多级 TEX 与字体页运行期内容的两个硬冲突见 [title-texture-store.md](title-texture-store.md) 的“多级 TEX”小节。证据：`build/native-title-v243/evidence/{title-font-resident-cpu-schema-v1,title-font-original-loader-identity,title-font-original-page-resolver,title-font-original-page-resolver-dti,title-original-mip-header-shape,title-font-factory-payload-bounds-v1,title-font-predictive-shape-v1}/`。

# 标题用字体：resident 资源与原加载器

原输入是 MHGU 1.4.0 Switch `nativeNX/loc/arc/resident.arc`；不以成员名猜别名或根据当前文案裁剪字形。本次 census 为 **197 个成员、95 类**，其中 14 个 TEX 并非全部字体。`font_festa_00_HQ`…`_09_HQ` 一共 **10 页**，每页 1024² RGBA8、完整 11 级；其余四个 resident TEX 是单级。10 页全链若同时驻留，每页 256 KiB 对齐时共需 55 MiB CDRAM，不应为了启动预载全部。原 `GUI\\02_common\\font\\button_festa` 的 GFD 不是第 11 个 font_festa 页。

| 原表 slot | 类与主载荷 | 长度 | 头部与界限 |
|---:|---|---:|---|
| 10 | `rGUIFont` `0x2d462600`，`font_festa` | 429,662 | `GFD\0/0x00010f06`，+0x18 页数 10；+0x1c=21,478；20B 条目由 0x66 延伸至文件尾 |
| 12 | `rGUIFont`，`button_festa` | 1,496 | 同版本，+0x18 页数 1；+0x1c=70；20B 条目由 0x60 延伸至文件尾 |
| 13 | `rGUIIconInfo` `0x07f768af`，`fontIcon` | 870 | `GII\0/0x00010000`，+8=69；后续图标语义仍由原解析器决定 |

以下是原 `main` guest 地址。`rGUIFont` DTI `0x1994d84` 的 +0x08 创建 `0xd81384`；构造实际实例 vptr `0x1994d10`，+0x2c 的 Load 是 `0xd814b8`。它包装传入 stream 后读原 GFD magic 和版本，通过 `0xa2710c` 等原读函数填表。分页状态机 `0xd82704` 等待加载；`0xd82850` 使用原 `%s_%02d%s` 组名，`0xd8287c` 取 rTexture DTI GOT `0x1a3f6e0 → 0x23255d0`，`0xd82880` 调原资源解析器虚槽 +0x30（最后参数为 2）。页引用仍由原资源系统解析，不用字幕名、字符串或现成图替代原表。`rGUIIconInfo` 的 raw DTI 首地址见 `0xd8371c`；`0xd82e7c` 构造实际 vptr `0x1994d98`，+0x2c Load `0xd83024`，使用同一类原 stream 读取 GII 头和分段内容（`0xd83054`、`0xd83108`）。

目前未把这两个原 CPU profile 接入 MRSC，未承诺过滤后的 resident 能满足游戏，也未证明 glyph draw 走已核 TGUI Texture 2D。原解析器接入、字体多级选页、glyph draw 与菜单文字依然是端上待办。证据：`build/native-title-v243/evidence/{title-font-resident-cpu-schema-v1,title-font-original-loader-identity,title-font-original-page-resolver,title-font-original-page-resolver-dti,title-original-mip-header-shape}/`。

# 标题 TEX 直读：TTX v1

适用输入：MHGU 1.4.0 Switch `warning_eng.arc`、`title_eng.arc`。`tools/mhxx/stage_title_textures.py` 复用 `Arc.member_data` 严格解压。身份不是文件名或 GUI 顺序，而是**原 80 字节 ARC 表条目**。文件名 `<sha256(key)>.ttx`；同键不同内容拒绝。只消费本机原件，不更改原 ARC 或部署 ARC 原压缩体。

TTX v1 为 144 字节小端头：`TTX\0`、`u32 version=1`、`key[80]`、六个 `u32`（width、height、format、level0Bytes、sourceMips、payloadBytes）、`sha256(payload)[32]`。format 0/1/2 为 BC1/BC3/RGBA8。头之后仅 GXM-swizzled mip 0，两个长度字段相等。转换先去 Tegra GOB/sector 排列，再转 GXM；不能直接对 Tegra 原像素做 GXM swizzle。验证对全部 23 个成员逐段反 swizzle 后按独立 GOB 公式与源字节比较，非单纯置换往返。11 BC1、7 BC3、5 RGBA8；20 个单级，三个 RGBA8 是 11/11/9 级，TTX v1 不表示完整 mip 链。分别按 256 KiB 分配时，该批若全驻留共需 35,651,584 字节 CDRAM，不预加载整个集合。

```sh
R=build/native-title-v243
python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/title-textures-new" -- \
  python3 -B tools/mhxx/stage_title_textures.py \
  --romfs references/repacks/switch_pack/updated/romfs \
  --out "$R/title-textures-new"
```

## 绑定原版对象与提交点（静态，不是设备运行证据）

以下地址是 guest 地址，原 NSO raw 减 `0x200000`。

- ARC factory 的入口匹配 LR `0xd3a7c0`，原 `Load` 虚调用在 `0xdcac80`，返回点为 `0xdcac84`。`rTexture::Load` `0xd51464` 先以 `0xa260d4` 包装传入 stream，再由 `0xa2710c` 读取；后者 refill 走源 stream 的 `+0x34`，跳位助手 `0xa26fe4` 也是由读补充缓存，不把 guest TEX 改成 TTX 字节。原尺寸/倒数在 `rTexture+0xdc/+0xe0` 和 `+0xd4/+0xd8`，计算出的 low 指针写 `+0xd0`。构造 `0xd09098/0xd0915c` 共用 `0xd084a4` 不是 GUI 专用调用，不能全局短路。
- `rGUI` 纹理表来自资源头 `+0xe8`，步长 0x40：`0xd80774` 取首项 `+0x28`，`0xd808b0` 写 resolver 返回值。`0xd80884`／`0xd808ac` 的这条分支与 `rTexture` 共用 DTI GOT（`0x1a3f6e0 → 0x23255d0`），另一个 DTI 分支不在该结论内。GUI `0xc4fe10` 调 `0x742aa0(ctx, entry)`，读 `[entry+0x28]` 再读 `+0xd0`，更新 draw context 的 `+0x2054`。不能按文件名或最近载入猜绑定。`0xd096d4` 是 release 而非必然销毁；真正的 low 析构 `0xd093ec` 可经 vtable 或 deleting dtor `0xd096ac` 进入。GPU 完成前不得释放仍被 draw 引用的槽。
- `0xc4fdc8` 写 `ctx+0x1d8=0xd7376b18`；低 12 位 `0xb18` 是 MFX `TGUI`，包含 `VS/PS_GUI_{Polygon,Texture,Blend,Dev}`，不等同于一个纹理 shader。Texture 的 IA `0x117`（`IA_GUI`）声明 Position、Color、TexCoord；`0x2d7` 的 `CBGUIMatrix` 含 `fGUIMatrix`，`0x2db` 的 `CBGUICoord` 含 `fGUIUVClamp`／`fGUIInvTextureSize`。原 `0xc4eca4` 将矩阵存放地址写 `ctx+0x18bc`；`0x742c00…0x742de0` 的 `entry+4 & 4` 分支写 `ctx+0x18dc` 所指的 UV 参数。不同变体如何解释这些字段仍须分别确认。
- GUI 四顶点 `0xc50224 → 0xc50234 → 0xc5023c`，分别调用 `0xa826fc`／`0xb3eff4`／`0xa82760`，每顶点 24 字节。原缓冲指针链为 `[0x1a38eb8] → 0x232668c` 单元，再取活动对象 `+0xb0`，加原顶点偏移（`gui+0xbc`，送入 `ctx+0x138`）。这是 `0xc4feb4` 路径，不覆盖 `0xc50290` 或字形等。`uMovie` 对应 `0xb5b888 → 0xb5b898 → 0xb5b8f0`，每顶点 16 字节；公共 `0xa86cbc` 只是资源描述处理，不提供统一顶点或帧边界。
- 原版 acquire 包装函数实际入口 `0xa6a28c`（`0xa6a288` 是 literal），GOT 引用在 `0xa6a2d8`。原 present 包装入口 `0xa6a30c`（`0xa6a308` 是 literal），其 GOT 引用在 `0xa6a328`，原 `0xdbe66c` 经 `0xdbe7dc → 0xdc0524 → 0xdc05cc` 调到该包装。该分支及原选帧保留；对接 GXM 时仍须验证原端 draw context 与此 frame owner 配对，不在 decoder 上传或 GUI 单个 draw 时提交 scanout。

本轮只完成离线数据和未挂原 guest 的 Vita GXM 文件加载器目标代码；不激活两个 ARC，不声明出画。正式记录见 `build/native-title-v243/evidence/{title-textures-native-stage,title-texture-source-compare,title-texture-arm-object,original-title-render-boundary}/`。

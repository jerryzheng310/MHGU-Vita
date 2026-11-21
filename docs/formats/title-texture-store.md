# 标题 TEX 直读：TTX v1 / v2

适用输入：MHGU 1.4.0 Switch `warning_eng.arc`、`title_eng.arc`。`tools/mhxx/stage_title_textures.py` 复用 `Arc.member_data` 严格解压。身份不是文件名或 GUI 顺序，而是**原 80 字节 ARC 表条目**。文件名 `<sha256(key)>.ttx`；同键不同内容拒绝。只消费本机原件，不更改原 ARC 或部署 ARC 原压缩体。

TTX v1 为 144 字节小端头：`TTX\0`、`u32 version=1`、`key[80]`、六个 `u32`（width、height、format、level0Bytes、sourceMips、payloadBytes）、`sha256(payload)[32]`。format 0/1/2 为 BC1/BC3/RGBA8。头之后仅 GXM-swizzled mip 0，两个长度字段相等。转换先去 Tegra GOB/sector 排列，再转 GXM；不能直接对 Tegra 原像素做 GXM swizzle。验证对全部 23 个成员逐段反 swizzle 后按独立 GOB 公式与源字节比较，非单纯置换往返。11 BC1、7 BC3、5 RGBA8；20 个单级，三个 RGBA8 是 11/11/9 级，TTX v1 不表示完整 mip 链。分别按 256 KiB 分配时，该批若全驻留共需 35,651,584 字节 CDRAM，不预加载整个集合。

```sh
R=build/native-title-v243
python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/title-textures-new" -- \
  python3 -B tools/mhxx/stage_title_textures.py \
  --romfs references/repacks/switch_pack/updated/romfs \
  --out "$R/title-textures-new"
```

加 `--full-mips` 时，20 个单级文件与 v1 逐字节相同；三份 `HD_dl00/01/02_HQ` 用相同 144 字节头、`version=2`，只接受已核实的方形 RGBA8 完整链（1024²/1024²/256²，11/11/9 级）。`level0Bytes` 保持首级字节数，`payloadBytes` 和 SHA 改为整条链的长度和散列。按原 TEX `+0x14` 表逐级取 `max(w*h*4,512)`，去原 GOB/sector 排列和 padding，逐级 GXM swizzle 后紧接拼接；没有重新生成 mip 或更改像素。父验证 `title-textures-native-full-v2/` 的全部 31 级逆置后的纹素与独立 GOB 解析原源一致。整链分别 5,592,404／5,592,404／349,524 字节。

离线 v2 的紧排列与 Vita3K `renderer/src/texture/cache.cpp` 的方形 RGBA8 路径一致，仅作为辅助。Vita 直读层已支持 v2：probe 验整链 SHA，lazy load 再核版本、尺寸、级数、首级及整链长度和 SHA，分配按整链向上对齐至 256 KiB，再向 `sceGxmTextureInitSwizzled` 传入级数（Vita3K 实现编码为 `mipCount - 1`）。v1 历史 mip0-only 文件可识别但不能装载，不把它当完整链。这部分通过严格 ARM 编译，**尚未验证 Vita 实机采样**。

原版 `rTexture` factory 仍只启单级：`0xd51540…0xd517e8` 依据优先级和质量槽选择 base／级数，`+0xe4` 是头部解出的原深度，`+0xe8` 由头部尺寸移位量加跳过的首级数得到，不是 mipCount。`0xd51a84` 的读取／临时 mip 指针不能并入现有的无像素低层构造分支。整链支持不等于原版已使用三份多级纹理。

## 绑定原版对象与提交点（静态，不是设备运行证据）

以下地址是 guest 地址，原 NSO raw 减 `0x200000`。

- ARC factory 的入口匹配 LR `0xd3a7c0`，原 `Load` 虚调用在 `0xdcac80`，返回点为 `0xdcac84`。`rTexture::Load` `0xd51464` 先以 `0xa260d4` 包装传入 stream，再由 `0xa2710c` 读取；后者 refill 走源 stream 的 `+0x34`，跳位助手 `0xa26fe4` 也是由读补充缓存，不把 guest TEX 改成 TTX 字节。原尺寸/倒数在 `rTexture+0xdc/+0xe0` 和 `+0xd4/+0xd8`，计算出的 low 指针写 `+0xd0`。构造 `0xd09098/0xd0915c` 共用 `0xd084a4` 不是 GUI 专用调用，不能全局短路。
- `rGUI` 纹理表来自资源头 `+0xe8`，步长 0x40：`0xd80774` 取首项 `+0x28`，`0xd808b0` 写 resolver 返回值。`0xd80884`／`0xd808ac` 的这条分支与 `rTexture` 共用 DTI GOT（`0x1a3f6e0 → 0x23255d0`），另一个 DTI 分支不在该结论内。GUI `0xc4fe10` 调 `0x742aa0(ctx, entry)`，读 `[entry+0x28]` 再读 `+0xd0`，更新 draw context 的 `+0x2054`。不能按文件名或最近载入猜绑定。`0xd096d4` 是 release 而非必然销毁；真正的 low 析构 `0xd093ec` 可经 vtable 或 deleting dtor `0xd096ac` 进入。GPU 完成前不得释放仍被 draw 引用的槽。
- `0xc4fdc8` 写 `ctx+0x1d8=0xd7376b18`；低 12 位 `0xb18` 是 MFX `TGUI`，包含 `VS/PS_GUI_{Polygon,Texture,Blend,Dev}`，不等同于一个纹理 shader。`0xc4fd88` 的 GOT `0x1a3efb4 → 0x1992628` 在 `+4` 读出 selector 1；这才对应 TGUI 第二对 `VS/PS_GUI_Texture`。Texture 的 IA `0x117`（`IA_GUI`）声明 Position、Color、TexCoord；`0x2d7` 的 `CBGUIMatrix` 含 `fGUIMatrix`，`0x2db` 的 `CBGUICoord` 含 `fGUIUVClamp`／`fGUIInvTextureSize`。原 `0xc4eca4` 将矩阵存放地址写 `ctx+0x18bc`；`0x742c00…0x742de0` 的 `entry+4 & 4` 分支写 `ctx+0x18dc` 所指的 UV 参数。不同变体如何解释这些字段仍须分别确认。
- GUI 四顶点 `0xc50224 → 0xc50234 → 0xc5023c`，分别调用 `0xa826fc`／`0xb3eff4`／`0xa82760`，每顶点 24 字节。原缓冲指针链为 `[0x1a38eb8] → 0x232668c` 单元，再取活动对象 `+0xb0`，加原顶点偏移（`gui+0xbc`，送入 `ctx+0x138`）。这是 `0xc4feb4` 路径，不覆盖 `0xc50290` 或字形等。`uMovie` 对应 `0xb5b888 → 0xb5b898 → 0xb5b8f0`，每顶点 16 字节；公共 `0xa86cbc` 只是资源描述处理，不提供统一顶点或帧边界。
- `0xb3eff4` 增加 `ctx+0x6c` 是**录制命令**，同时写 `ctx+0x3c` 所指的 8 字节排序记录（key、命令指针）。原 `0xdbe9c8` 消费排序后的范围并可合并 draw，不能以录制回调顺序当实际绘制顺序。`0x741624` 从 `gui+0xcc` 的 selector 选 blend，但另有遮罩覆盖分支；`0x741844` 从 `gui+0x108` 的低四位选择采样（前四项 `SSWrapLinear`、`SSClampLinear`、`SSWrapPoint`、`SSClampPoint`）和 UV 函数。不能用 `ctx+0x54` 当 blend 状态。
- 原版 acquire 实际入口 `0xa6a28c`，普通帧由 `0xdc0874` 尾跳（`0xdc0bdc`），入口在 `0x5dae28` 等处调用。其 `r0 = renderer+0x34100`，对应 `0xdc05cc` 调 present `0xa6a30c` 时传入的同一字段；初始化 `0xdbc454` 也是 acquire 调用，不是普通帧。普通路径 `0xdc0874` 先结束上一帧再 acquire；不能用 acquire 回调清掉上一帧尚待提交的数据。原 present 前有 `0xdbe66c → 0xdbe7dc → 0xdc0524`；仍须把**实际排序消费**的 draw 与该帧和目标对应，不能只因共用 wrapper 就假定录制与提交同线程。

## 单级原版 factory 接入（已交叉编译／链接，未运行）

`native_resources.c` 只在原 ARC LR `0xd3a7c0` 和原 TEX key 下启用。`title_texture_probe` 用 `sceIo` 验证 exact key、长度和 payload SHA，不初始化 GXM；缺失、错误或 `sourceMips != 1` 明确拒绝。保留 MtArc stream（`0x1992740`，Size vslot `+0x4c → 0xd3ab94` 读 `+0x1c`，即原未压缩长度）和 `0xdca65c` 原 factory。原 `Load` 仅在 `0xdcac84`、同 stream、`rTexture` vptr `0x19936dc`、`+0x54` 长度和空 `+0xd0` 一致时接管。

调用原 `0xd0804c(0x210,0x10)` 与 `0xd09098`，按原动态纹理调用 `0xb5982c` 的无像素输入 ABI 构造 low；`0x1a43bcc → 0x19914a0`，low 实际 vptr `0x19914a8`。与已验证 TTX 关联成功才更新 `rTexture+0xd0…+0xeb`，并由原 factory 发布；返回（含 cache）须能匹配同对象/low/key/尺寸/格式/mips/SHA，否则拒绝。原 `0xd093ec` retire 不做 GXM。后续渲染侧 acquire 才可创建真实 GXM 描述符，且必须重新验证与 probe 相同的内容，GPU Finish 后才允许回收在用资源。

另有精确的原 cache 命中：`warning_eng` 和 `title_eng` 各有相同的四个法律／厂牌纹理。两 ARC 的 raw key 前 76 字节相同，只有最后的 payload offset 不同；原 TEX 解压数据及 TTX 实体各自逐字相同。未进入 scoped Load 的原工厂返回允许该 offset 差异，但仍须匹配同一活 pair、完整元数据与 SHA；新建仍用完整 80 字节 key，后续文件直读也不会改为另一 key。

证据：`build/native-title-v243/evidence/{title-textures-native-stage,title-texture-source-compare,title-tex-original-ctor-review,title-single-tex-link-inspect-v3,title-cross-arc-texture-identities,title-tex-cache-alias-arm,title-source-mip-texels-v2,title-textures-native-full-inspect,title-full-mips-runtime-arm-v1,title-tex-load-quality-branch-exact,title-runtime-begin-end-binding,title-gui-original-queue-sort,title-gui-original-blend-writer}/`。前两次 ELF 审查脚本分别错用 manifest 字段名、把生产 `--whole-archive` 的符号存在当作安装，记录保留；v3 检查了归档实际引用和 Boot 调用。GUI capture 不安装、纹理 GXM acquire 尚无调用方、两个 ARC 索引仍 inactive；不声明出画。

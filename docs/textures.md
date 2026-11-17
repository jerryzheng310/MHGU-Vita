# 纹理路线

本页只记当前有效路径、当前批次事实和未闭合边界；旧探针逐轮记录见 evidence 与[历史归档](archive/README.md)。

## 1. 固定路径

TEX 的 BC 数据是 Tegra blocklinear，不是 GXM 线性数据。离线转换固定三步：

1. Tegra blocklinear → tight linear BC 中间态：按 512 B GOB／16 B sector 位序搬块，完整 mip 表按 padded 字节数与偏移校验。
2. tight linear → GXM 块 Morton swizzled：每个原始 4×4 BC 块按 GXM 顺序搬移（row 偶位、column 奇位、矩形长轴 bands）。
3. GPU 采样态是 GXM native UBC 块序；BC1／BC3 块只搬移，不解压、不改块字节、不重新编码。

去块前后 BC 块集合一致，inverse 逐字节等于中间态（51 sheet／487 mip 验证）。当前场景只上传 level 0；
mip 链参与转换校验，但 GPU mip 过滤尚未接。

## 2. 当前场景与计数

- 44 mesh（43 个地图材质 mesh＋1 个 actor mesh）、46 texture、pack 18,993,152 B、零截断。
- 地图固定 `stage/m24d/a01.arc` 五 MOD：m24a01d、a00、c00、c01、sky；c00／c01 按 SDL mPos／mAngle 放置，其余原始 world 坐标。Scene_Material 无 sheet 的 1 prim／145 顶点／163 三角形记录为非主色排除。
- actor 五材质批 `em071_01/05/02/07/04_BM`，body=`em071_01_BM`；五批共享同一条 10512 顶点动态 skin，不是重复画五遍。
- 地图 73 个主色 prim 使用原生 UV0；actor 52 个 UV prim／8785 顶点，17 个无 UV bridge prim／1727 顶点保留顶点／权重／pivot，不进主色 draw（1527 三角形为零面积，只读研究结论）。
- UV0 由完整 FVF 与 MFX 声明匹配，不按相关度猜；负坐标和 >1 铺砖保留，不翻 V、不 planar 重写。
- 绑定来自 MRL 主色参数块：材质记录 `+0x04` 是去掉最后异或的 CRC32 名哈希；608 B 块 `+0x58`、800 B 块 `+0x7C` 是 1-based 贴图索引；832 B 块在 `+0x9C` 有 tag `0x371DCDC3`、`+0xA0` 为该索引，这是当前 actor／body 绑定的关键证据。m24d 36/36、m17d 14/14 全覆盖。
- 转换 corpus 与场景计数分开：当前两包 51 sheet／487 mip；这不是“游戏全部纹理格式已验”，也不是场景 texture 数。
- 不沿用旧“CDRAM 纹理 80 MiB”等未落地预算：当前只有 scanout 用 CDRAM；纹理、depth、其他 GPU 输入仍在已映射 main memory。不能用旧估算证明全游戏资源能装下或据此迁移内存。

## 2b. 原游戏 TEX 上传→GXM 接缝设计（未实现）

静态链已证：rTexture.Load（raw 0xb520f8）解析 DPPH（magic/version1/0x50B 条目＋名字），Load 内无 NVN；像素上传经 NVN 面到达本项目 HLE 已有入口（nvnTextureInitialize/WriteTexels，v155/v173 带 identity 与 honest 拒绝）。现有 WriteTexels 只接 R8/RG8/RGBA8/BGRA8 原字节；BC/m24d43 族显式拒绝，不假成功。接缝设计：

1. 离线侧：转换器输出 GXM 成员作为 store kind3，MRSC 行 key80 改存**源 TEX 载荷 SHA-256 的十六进制**（64 字符合 80B 行），bytes 字段仍为存盘的 GXM 转换后内容；LMT 16MiB/SPK 64MiB 逐 kind 上限不变，kind3 另定上限。
2. 运行时侧：WriteTexels 发布时对 BC 族载荷计算 SHA，命中 kind3 行则绑 GXM 转换体（同 Scene64 采样路径），未命中仍 NOTREADY；RGBA 族维持现有原字节路。不猜格式、不回退白块。
3. 边界：key 必须来自**上传载荷**而非名字（名字只在 DPPH 内，NVN 层不可见）；命中失败是诚实拒绝不是错误崩溃；未实现前本设计不算任何功能宣称。

boot 散 .tex 已按镜像恒等直发（无需类型桥）；ARC 内嵌 TEX 成员若需上设备再按 SPK 同型 Read detour＋kind3 profile 扩展，本轮未实现。

## 3. TEX 头与 native layout

| 偏移 | 含义 |
| --- | --- |
| `+0x00` | `TEX\0` |
| `+0x08` u32 | bit0..4 = mip 数 N；一个置位在 `6+log2(w)` = 宽；一个置位在 `19+log2(h)` = 高 |
| `+0x0C` | bit8..15 = 格式（`0x17`=BC3 1.0 B/px、`0x13`=BC1 0.5 B/px） |
| `+0x10` u32 | 像素载荷字节数 = member − (20 + 4N) |
| `+0x14` u32[N] | 各 mip 偏移；level0=0，level-1 偏移 = level0 字节数 |
| `+0x14+4N` | 像素数据起点（level0 在前） |

Pack 的 texture header 用 flags bit3 标记 GXM native swizzled layout；没有 bit3 的 legacy row-major sheet
在 `InitSwizzled` 前拒绝，不回退 linear，也不换白块。header 宽高／mip 表／`w*h*bpp` 三条互相闭合，
不符即 `PackError`，不猜。

`blockHeight` log2=4 只由本批 body／sky05／kusa01 的跨 mip 相关性观察支持（cap4 约 0.97–0.98，
cap5 约 0.02–0.10）；它是本批内容验证，不是 TEX 头直接携带的全游戏通用定理。

## 4. 格式、初始化与采样

- BC1／BC3 原始块 → UBC1／UBC3，ABGR 保留 alpha。当前场景 sampler 用 REPEAT；具体按 sheet flags／角色（sky、alpha mask、cutout）决定，不一律同状态。
- 资产只调用 `sceGxmTextureInitSwizzled`；数据来自已映射 staging 的 `base+offset`，不是 pack `.rodata` 地址；上传前检查有效范围、长度和分配／纹理所需对齐。
- 资产 `InitLinear` 已在实机返回 `0x805b0009 UNSUPPORTED`，禁止再作为路线或失败回退。
- 白 RGBA8 纹理只是既有 gizmo utility（`InitLinear`，8×8），不是任何资产失败替代；资产初始化失败直接报错／中止场景。
- 只覆盖当前已研究 BC1／BC3 与当前 FVF；BC4／BC5／BC7、完整 alpha 规则、mip 过滤未验。

## 5. 硬件与 GXM 约定（当前有效）

- 2 个 CDRAM 颜色面（front／back），每块按 0x200000（2 MiB）分配，960×544×4 payload；LCD scanout 需要物理连续 varange。
- GXM 四 context rings（VDM／VERTEX／FRAGMENT／USSE）请求 `USER_RW_UNCACHE`；HOST 保持 `USER_RW`（cached），不改既有大小／属性／init flags。
- 参数缓冲 1 MiB；UBUF 0x4000；不新增 stencil／clip／viewport 猜改；opaque fragment program 的 blend 为 NULL（SDK 默认），无 startup blackout。
- 不把纹理初始化 rc0、校准标记或 56 Draw rc0 当画面验收；v64 画面由用户确认。

## 6. 已验收／未闭合

**已验收（v64）**：当前诊断场景 44 mesh／46 texture 在实体 PSV 显示，龙、地图和天空贴图正常（用户确认）。
这只覆盖该场景 BC1／BC3 level0 与当前采样组合。

**未闭合**：完整 mip／过滤、草 PGRS、items/effects、完整雾／光照／lightmap、完整材质 alpha／cutout 规则、
原版 LMT、全游戏所有纹理格式／alpha／mip。不把本批结果泛化为全游戏已验。

## 7. 历史与索引

- 旧 InitLinear／ETC1／PVRTC4／Scene38／UBC 探针结论是历史，不是当前路线；旧正文见 [archive](archive/README.md)，原始失败见 [UBC 证据](evidence/vita-ubc-hardware-v1/README.md)。
- 当前验收：[v64 实机](evidence/vita-native-scene-accepted-v64-v1/README.md)。
- 纹理／材质／UV 来源：[场景整合](evidence/scene-native-layout-v1/README.md)、[骨索引误映射](evidence/switch-mod-binding-v1/README.md)。

## 菜单 UI 贴图：格式覆盖已量化（2026-11-18）

`eng/GUI/**/*.tex` 全量 354 个文件逐个解析（证据 `docs/evidence/vita-mainline-v64-route-v1/ui-tex-census-run4`）：
BC3 **297**、BC1 **48**、未压缩 RGBA8 **9**。头恒等式 354/354、BC 面积闭合 345/345、RGBA8 闭合 9/9、
mip 偏移表 354/354。**新已证规则：每级 mip 有 512 字节下限。**
`0x17`=BC3 由 BC7 结构排除判定（232/297 含首字节为 0 的块，BC7 首字节必须携带 mode 位），
详见[格式笔记第 8 节](formats/switch-arc-tex-mod-gui.md)。

因此 **345/354（97.5%）菜单贴图走已实机验收的 BC1/BC3 块置换路线**。余 9 个 RGBA8 文件由
`tex_gxm.py` 新增的 **1×1 纹素 4 字节块**路径处理（同一 Morton+bands 置换，独立 profile id
`gxm-swizzled-rgba8-1x1-pow2-band-v1`）。该扩展已证：BC 路径 200 例输出与 Git HEAD **逐字节相同**、
`LAYOUT_PROFILE` 身份串不变（v64 pack 身份不受影响）；9 个真实文件长度保持＋精确往返。
**未压缩 swizzled 的实机采样接受尚未取得**，此处只证地址代数，不宣称硬件验收。

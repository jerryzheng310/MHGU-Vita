# Switch MHGU 1.4.0 资源容器：实测笔记（ARC／TEX1／MOD 0xD4／GUI）

**定位**：本文是**只读实测**记录，对象是 `references/repacks/switch_pack/updated/romfs/nativeNX/`（12,311,983,212 字节 / 35,531 个文件）。每一条都注明**证据强度**：`已证`＝在全量或大样本上逐字节成立；`倾向`＝多数样本成立但有反例；`未解`＝有候选但被反驳或无法区分。**没有一条是推测写成的结论**。3DS 侧格式见 `docs/evidence/3ds-formats/arc-tex-mod-mrl-lmt.md`；本文只写 Switch 侧差异。

**权威格式枚举**：NVN 纹理／顶点格式的完整表在参考工程 `references/MHGURecomp/runtime/nvn/formats.c`（`0x00`–`0x9B`，按 `0x41`–`0x50` 为 BC1/BC3/BC4/BC5/BC6/BC7 族、`0x79`–`0x94` 为 ASTC）。**遇到格式号一律先查这张表**，不要从数据反推枚举。

## 1. ARC 容器（已证）

`ARC\0`、u16 version（实测全为 `0x11`）、u16 成员数、u32 padding，随后每成员 80 字节（`name[64]`、`type_hash`、压缩长度、`size + flags<<29`、偏移），成员体多为 zlib。

全量普查（`tools/mhxx/asset_inventory.py --root …/romfs --sample 400`，证据 `aot-asset-inventory-v2`）：

| 指标 | 值 |
| --- | --- |
| `.arc` 文件 | **14,511**（9,364,724,318 字节） |
| 成员总数 | **258,272** |
| 越界成员 | **0** |
| `nativeNX/arc` | 10,595 包 / 186,054 成员（8,369,565,006 字节） |
| 语言目录（chS/chT/eng/fre/ger/ita/spa） | 各 289 包 + 非 arc 文件 |
| 松散非 arc 文件 | `.gmd` 11,999、`.gui` 1,972、`.qdl` 1,854、`.tex` 1,778、`.opus` 512 … |

成员类型按 payload magic（`type_magic_table`，266 个 type_hash）：`TEX\0` 54,927、`GMD\0` 26,437、`MRL\0` 17,772、`MOD\0` 17,755、`FUP\0` 13,463、`XFS\0` 8,117+4,392、`EFL\0` 6,338、`EAN\0` 5,185、`GUI\0` 4,915。

## 2. TEX1（已证容器、部分格式已证）

`nn::g3d` TEX1：`word[0]='TEX\0'`、`word[1]=0x200080a0`、`word[4]=payload 字节数`、`word[2]` 低 8 位＝mip 层数。

- **两种头**：无 mip 表 24 字节；有 mip 表 64 字节，`word[6..]` 为各层字节偏移（递增）。
- **mip 递推已验证**：某成员 level0 = 1,048,576、level1 = 262,144、level2 = 65,536 … 精确四级递减，末层停在 512 字节。**这给出一条不依赖头字段的 bpp 判定法**：`bpp = level0 / (边长²)`，边长由 mip 链反推。
- **`word[3]` 的位 8–15 是 format id**（倾向，500+ 样本相关）：`0x1f`→1.0 B/px 且后缀 `_NM`（117）；`0x17`→1.0 B/px 且 `_BM`（165）；`0x19`→0.5 B/px 且 `_BM+A`（104）；`0x13`→0.5 B/px 且 `_env_BM`（97）。
- **`0x1f` = BC5：已证（数值，非目视）**。`em001_00_NM_MIRROR`（1024²，1.0 B/px）按 BC5 解码后，法线不变量 `nx²+ny² ≤ 1` 在 **99.8%** 像素成立；同样字节按 BC3 解码只有 **91.3%**。法线图的这个不变量是格式特有性质，能区分两种 1.0 B/px 候选。
- **`0x17` 未解**：BC3 能按 1.0 B/px 解码（alpha 统计约 9% 全不透明 / 11% 全透明），BC7 无法在缺模式 0/2 时被排除；前 4096 块中 `byte0==0xFF` 占 5.3%（218 块），BC3 解释为 alpha 端点、BC7 须解释为保留模式块，**两种解释都未被排除**。判据缺口见第 6 节。
- **BC7 模式 0/2 本机不可解**：`tools/mhxx/switch_tex.py` 实现模式 1/3/4/5/6/7 与 2 子集分区表（结构自检通过），模式 0/2 需要 3 子集分区表（64 行分区 + 64 对锚点）。**本机无任何 BC7 参考实现**（已 grep `/usr/include`、`/usr/share`、`/usr/lib/python3*`、`references/`、`/tmp`），因此显式 `SwitchTexError` 并给出块号，**不凭记忆填表**。

## 3. MOD 0xD4（结构已证，顶点部分已证，放置未解）

与 3DS MOD 同构，版本号 `0x00d4`。头部（实测两样本逐字段核对）：

| 偏移 | 含义 | 证据 |
| --- | --- | --- |
| `+0x00` | `MOD\0` | 已证 |
| `+0x04` | u16 version `0xd4` / u16 未解 | 已证 version |
| `+0x08` | u16 primitiveCount / u16 materialCount | 已证 |
| `+0x0C` | totalVertex | 已证（等于 Σprimitive.vertexCount） |
| `+0x10` | totalIndex | 已证（等于 ΣfaceCount + primitiveCount） |
| `+0x14` | totalPolygon | 已证 |
| `+0x18` | vertexBufferSize | 已证（等于 Σ vertexCount×stride） |
| `+0x20` | 节点数 | 倾向（mod_1 的 2 与变换块数一致；mod_0 的 11 与 292 不一致） |
| `+0x28` | 六个递增 section 偏移 | 已证 |

六个 section：**关节表**（32 B/条：`u32 id` + 3×u32 0 + `f32 xyz` + `f32 radius`）、**材质表**（128 B/条，与 3DS `MATERIAL_SIZE` 相同）、**原语表 + 变换块**、**顶点缓冲**、**索引缓冲**、末尾 4 字节。

**四条独立等式在两个样本上精确成立**（`mod_0` 346,996 B，`mod_1` 7,136 B，证据 `aot-resource-package-v1` 相邻批次的 dump）：

| 等式 | mod_0 | mod_1 |
| --- | --- | --- |
| `Σ primitive.vertexCount == totalVertex` | 7,221 ✓ | 205 ✓ |
| `Σ (vertexCount × stride) == vertexBufferSize` | 266,784 ✓ | 5,740 ✓ |
| `Σ faceCount == totalIndex − primitiveCount` | 13,676 = 13,713−37 ✓ | 302 = 341−... ✓ |
| 索引缓冲字节 == `2×(totalIndex+1)` | 27,428 ✓ | 684 ✓ |

**原语记录 48 字节**，字段顺序与 `tools/mhxx/mod.py` 的 `PRIMITIVE` 相同（flags u16、vertexCount u16、materialBits u32、u16、stride u8、vtype u8、vertexStart u32、vertexBufferOffset u32、u32、faceStart u32、faceCount u32、u32、mesh u32、u32、u32）。前 `primitiveCount` 条之后紧跟**变换块**。

**索引缓冲**（已证）：u16 三角带，`0xFFFF` 为 strip 重启符，索引为绝对索引，读取时减去 `vertexStart`。首段实读 `0 1 2 3 / 2 4 2 5 / 0 65535 / 6 5 7 4 8 4 …`。

**变换块 144 字节**（已证）：`[u32 id, 0, 0, 0]` + 8×`float4`，且 `row0=bbox 中心 xyz + 半径`、`row1=min xyz`、`row2=max xyz`、`row3..5=3×3 旋转`、`row6=平移`、`row7=半尺寸`。**校验方式**：全部 294 块（两样本）满足 `center == (min+max)/2`（容差 1e-2）且 `min ≤ max` 逐分量成立。

**顶点解码（已证，能出图）**：
- 未压缩原语：`f32 xyz @ +0`，已是模型空间坐标（`mod_1` 的 z 最大值 188.463 与变换块 `max.z` 逐位一致）。
- 压缩原语：`s16 xyz × (1/256) @ +0`。
- 证据：用该规则把 `arc/enemy/em027_00.arc` 的 MOD 渲染成图（`build/mhgu-inventory/mesh/mod0_body_s16.png`），得到一只有翼四足怪物，比例、左右对称、轮廓完整。

**放置未解**：把 `arc/village/v03/a00.arc` 的 28 个 MOD 直接合并会散架；按头部 8 个 float 当 `center/radius` 平移后世界包围盒炸到 `y ∈ [−45125, 130]`。这与 3DS 笔记里「多个 chunk 相加会错位，每 chunk 的放置／joint 变换尚未应用」是同一条现象。**头部那 8 个 float 的语义被 28 个 chunk 反驳**，不再沿用。可用的强约束：相邻 chunk 的边界顶点应当重合，可据此反解放置矩阵并自动判对错。

**`vtype` 语义未解**：实测值 `0x04`／`0x44`／`0xc4`，与 stride（12–44）组合决定属性集。候选解释（低位为"有位置"等位域，或指向 NVN 顶点格式号）**均未被证实**；按 NVN 表直接套 `vtype` 会落到 BC3 一类纹理格式上，明显不通，因此不采用。

## 4. GUI / GFD（记录数组已证，节点实例/层级未解）

`.gui` 共 1,972 个松散文件 + 4,915 个 `GUI\0` 成员。已确认：

- `magic='GUI\0'`（4 字节）、`+0x08` == 文件长度（**207/207 样本**）、`+0x98/+0x9c` 为屏幕宽高（206/207，反例 `dbgResident.arc` 的 `developMessage` 为 400×240）。
- 字符串表：`eng/GUI/03_title/menu.gui` 在 `0x8c60` 起为 NUL 分隔节点名，共 151 个，例如 `up_bg / attention_bg / attention / style / board / board_name / board_style / ctpl_A / ctpl_B / logo_bg / logo_bg_emb / logo_emb00 / logo_emb01 / logo_x00 / logo_x01 / logo_text00 … ResourceId / AnimationId / SequenceId / Speed`；`save.gui` 有 `button_L / cursor_L / DEFAULT / SELECT`。
- **被反驳**：「`0xa4` 起为单调递增偏移表」在 **207/207** 样本上不成立（典型失败：`0x100` 处出现 `0x0`）。该假设已作废，不再作为结构依据。
- `font_festa.gfd`：`+0x1C = 0x53E6 = 21478 = (429662 − 0x66) / 0x14` 精确，据此 20 字节字形格起始于 `0x66`（`0x74` 起算得 21477.3，被排除）。

### 4.1 GFD 字形表（2026-11-18 新增，已证部分）

**记录起点不是常量 0x66**，而是由图集路径字符串决定（已证，两个独立样本精确成立）：

> 记录起点 = 路径字符串偏移 + 路径长度 + 1（NUL），且 `(文件长 − 起点) / 20 == +0x1C 的字形数`

| 样本 | 路径偏移 | 路径长 | 起点 | 恒等式 |
| --- | --- | --- | --- | --- |
| `eng/GUI/02_common/font/font_festa.gfd`（429,662 B） | 0x48 | 29 | **0x66** | (429662−0x66)/20 = **21478** = +0x1C ✓ |
| `eng/GUI/02_common/font/boss_demo.gfd`（1,313 B） | 0x40 | 28 | **0x5D** | (1313−0x5D)/20 = **61** = +0x1C ✓ |

路径形如 `GUI\02_common\font\font_festa`（反斜杠分隔、NUL 结尾）——**GFD 自己点名它的图集**。
注意：`eng/GUI/02_common/font/` 下**没有** `font_festa.tex` / `boss_demo.tex` 实体（只有
`button_festa_00_ID.tex`），图集实体待定位（可能在 arc 成员内）。

20 字节记录里**已证**的字段：

| 偏移 | 语义 | 判据 |
| --- | --- | --- |
| +0 u32 | **Unicode 码点** | font_festa 首段为 32,33,34,35,36,37 顺序 ASCII；boss_demo 为 0x2D,0x2E,0x3F,0x41… |
| byte[8] | **整数像素 advance** | ASCII 段 pen x = 0,6,13,21,38,50 与 advance 6,7,8,17,12 精确满足 `x[i+1]=x[i]+adv[i]` |
| byte[15] | 常量 0x14 | 21478/21478 恒为 20，boss_demo 也是 20 → 不是每字形高度 |
| byte[18..19] | 常量 0xFFFF | 21478/21478 → 哨兵 |

**未解**：字形在图集里的位置/尺寸字段（byte[4..7]、byte[9..11]、byte[16..17] 候选）。
已排除的读法：把 byte[4..7] 当单一 u32 字节偏移（CJK 样本得 0x3F536700，远超任何图集尺寸）。
图集实体未定位前，位置字段无法判定——这是当前正在攻的点（`build/gfd-structure-v1/`）。

## 5. 方法学：哪些指标能判定、哪些不能

这一节的教训是实测换来的，后续不要重犯：

| 指标 | 判定力 | 实测依据 |
| --- | --- | --- |
| 结构恒等式（Σ 计数、缓冲尺寸、`2×(n+1)`） | **强，可直接证伪** | 四条等式两样本精确成立 |
| 语义不变量（法线 `nx²+ny²≤1`） | **强，格式特有** | BC5 99.8% vs BC3 91.3% |
| 退化三角形比例／sliver | **弱，会误导** | 三角带天然含合法退化连接符；已知正确的 f32 解码同样有 56% 退化 |
| 边共享率（每条边被 2 个三角形共享） | **弱** | 已知正确解码 0.510，错误候选 0.496，分不开 |
| 顶点 distinct 数 | 中（能抓"塌缩成一点"的错误） | f32 误读使 326 顶点塌成 1 点 |
| 三角带相邻顶点距离比 | 中（需按 vtype 归一） | s16@0 在 `0x44` 上 0.621、`0xc4` 上 0.311 |
| 出图目视 | **决定性**（人眼可判形状） | 怪物图一眼可辨 |

## 6. 明确的缺口（不粉饰）

1. `vtype` 语义：决定每个原语的属性集与偏移；未解则只能对"多数原语"解码。
2. 村庄 chunk 放置矩阵：未解；候选（头部 center）已被反驳。
3. ~~TEX format id `0x17`：UI 侧仍与 BC3 不可区分~~ → **已解决（2026-11-18，见第 8 节）**：用 BC7 模式一元码的
   结构约束排除了 BC7（232/297 个 UI 贴图含“首字节为 0 的 16 字节块”，而 BC7 首字节必须有 mode 位）。
   `_NM` 侧经邻居单调性评分三次判为 BC5（`tools/mhxx/fmt_map.py`）仍为原有结论；BC7 模式 0/2 缺 3 子集分区表
   仍是本机工具限制（但 UI 路线不再需要它）。
4. GUI 节点 → 几何／状态的结构关系：未解；已有一个被全量反驳的假设。
5. 全部结论均为**离线**，场景验收仍 0/5。

## 7. 工具与证据

| 工具 | 作用 |
| --- | --- |
| `tools/mhxx/asset_inventory.py` | ARC 全量普查（表级，不解压）+ 步进采样 + `--selftest` |
| `tools/mhxx/switch_tex.py` | TEX1 容器、BC1/3/4/5、BC7 模式 1/3/4/5/6/7、`--probe`、`--mode-histogram`、`--needs-tables` |
| `tools/mhxx/switch_mod.py` | MOD 0xD4 规则表（逐条计分 + `CONTRADICTED_RULES` 保留被推翻的旧假设） |
| `tools/mhxx/mod_render.py` | 顶点候选打分、`--verify`、`--render --png` |
| `tools/mhxx/mod_decode.py` | 144 字节变换块、候选解码证伪、`--render-mod1` 基准图 |
| `tools/mhxx/gui_gfd.py` | `.gui`／`.gfd` 字段与规则（`--fit` 逐规则判决） |

证据目录（`docs/evidence/static-native/engine-entry-chain-v1/`）：`aot-asset-inventory-v1/v2`、`aot-resource-package-v1`、`aot-diagnostic-commit-v1/v2`。

参考：本文的格式枚举依据 `references/MHGURecomp/runtime/nvn/formats.c`；3DS 侧同名格式见 `docs/evidence/3ds-formats/arc-tex-mod-mrl-lmt.md`。

## 8. 原版菜单 UI 贴图集：全量清点与 0x17 判定（2026-11-18，已证）

范围：`eng/GUI/**/*.tex` 全部 **354** 个文件（原版菜单/UI 贴图集），逐个解析、非抽样。
脚本 `build/ui-tex-census-v1/census2.py`，证据 `docs/evidence/vita-mainline-v64-route-v1/ui-tex-census-run4`。

### 8.1 头规格在全量上闭合（已证）

按 [textures.md](../textures.md) 第 3 节的头规格（`+0x08` 单置位编码宽高、头长 `20+4N`）：

| 恒等式 | 结果 |
| --- | --- |
| A `payload == 文件长 − (20+4N)` | **354/354** |
| B BC 面积闭合 `payload == Σ max(512, bx*by*block)` | **345/345** |
| B2 RGBA8 面积闭合 `payload == Σ max(512, w_i*h_i*4)` | **9/9** |
| C mip 偏移表（level0=0、各级为正、和 == payload） | **354/354** |

**新已证规则：每级 mip 有 512 字节下限。** 4 个多 mip 文件的每一字节都由它精确解释
（例：`HD_dl00_HQ` 1024² RGBA8 11 级 = 4194304+1048576+262144+65536+16384+4096+1024+512×4 = 5,594,112 = payload；
`HD_rewardback_BM_NOMOP` 512² BC1 10 级 = 131072+32768+8192+2048+512+512×5 = 177,152 = payload）。
此前按"每级四分之一"算会在末几级少算，那是算法错，不是文件异常。

### 8.2 格式分布与转换覆盖

| id | 格式 | 文件数 | 像素字节 | 现有 converter |
| --- | --- | --- | --- | --- |
| `0x17` | BC3（1.0 B/px） | **297** | 196,514,816 | `tex_gxm.py` 块置换已支持 |
| `0x13` | BC1（0.5 B/px） | **48** | 35,550,208 | 同上 |
| `0x07` | 未压缩 4.0 B/px（RGBA8） | **9** | 16,159,744 | **缺**：需未压缩 Morton swizzle 路径 |

即 **345/354（97.5%）的菜单贴图落在已实机验收过的 BC1/BC3 块置换路线上**；缺口只有 9 个 RGBA8 文件
（`HD_cmn_icon_GSM` / `HD_demo_hadairo` / `HD_dl00..02_HQ` / `HD_lby_colorscale` / `HD_result00..01_GSM` / `map/HD_map_icon_GSM`）。

### 8.3 `0x17` = BC3：BC7 被结构排除（已证）

判据（格式特有、可证伪）：**BC7 把 mode 编成首字节低位的一元码**（mode N = N 个 0 后跟一个 1，N∈0..7），
所以**首字节为 0x00 的 16 字节块没有 mode 位，不可能是合法 BC7**；BC3 无此约束（首字节是 alpha 端点 0，可以为 0）。

实测：297 个 `0x17` 贴图共 **12,282,176** 个块，其中 **4,732** 个块首字节为 0，分布在 **232** 个贴图里
→ 这 232 个贴图**排除 BC7**。format id 是单值映射，故 `0x17` = BC3 成立；余 65 个贴图只是缺少可判别块，
与结论一致但未被独立证明。**这条不依赖 BC7 解码器，也不需要 3 子集分区表。**

### 8.4 字体图集：实体、格式与 deswizzle 已证（2026-11-18）

**实体**：GFD 的资源名 `GUI\02_common\font\font_festa` 本身就是 `loc/arc/resident.arc` 的成员；
它的图集是同一 arc 里的 **10 个成员** `font_festa_00_HQ` … `_09_HQ`，各 **5,594,176 B**。
GFD 头 `+0x18 = 10` 正是页数（boss_demo 为 6）。每页 TEX 头：**1024×1024、fmt id 0x07（RGBA8 4.0 B/px）、
11 级 mip、level0 = 4,194,304 B**（与第 8.1 节恒等式一致）。RGB 三通道恒 0xFF，**alpha 承载字形覆盖**。

**deswizzle 已证（目视决定性）**：用**基准自带的** `references/MHGURecomp/runtime/nvn/tegra.c`
（`tegra_deswizzle`，`bh_log2=4`、`bd_log2=0`、bpb=4）解出的 page 0 是**完全清晰、按码点排序**的字形页：
`!"#$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJK…`、Latin-1 重音、Latin Extended-A、希腊/数学符号。
证据 `docs/evidence/vita-mainline-v64-route-v1/atlas-deswizzle-run1`（+ pages-run1）、图
`build/atlas-verify-v1/ref_bh4_top2x.png`。**不要用手写的 swizzle 表**：本轮一个近似表只产出碎片，
基准数学一次到位。

**GFD 字段：x 与 advance 已证**（对 page 0 第 0 行逐字形比对实测墨列）：

| 码点 | 记录 x | advance | 实测墨列 | 判定 |
| --- | --- | --- | --- | --- |
| 0x20 空格 | 0 | 6 | 无墨 | ✓ |
| 0x21 `!` | 6 | 7 | [8,9] | ⊂ [6,13) ✓ |
| 0x22 `"` | 13 | 8 | [15,15] | ⊂ [13,21) ✓ |
| 0x23 `#` | 21 | 17 | [23,35] | ⊂ [21,38) ✓ |
| 0x24 `$` | 38 | 12 | [39,47] | ⊂ [38,50) ✓ |
| 0x25 `%` | 50 | 19 | [52,66] | ⊂ [50,69) ✓ |
| 0x26 `&` | 69 | 15 | [70,81] | ⊂ [69,84) ✓ |
| 0x27 `'` | 84 | 6 | [86,86] | ⊂ [84,90) ✓ |

即 **x = u16@4 / 256（8.8 定点像素）**、**cell 宽 = byte[8]**，图集按码点顺序密排。

**未解（不粉饰）**：完整的行/列/页分配规则。已观察到 x 在 pen 跨 256 时回绕（记录 24 的 x=7 = 263 mod 256），
行距 24 px，行宽 1024（row 0 = U+0020..0076，advance 累加 1012+12 = 1024 精确）；但按此顺序密排模拟
在记录 88（U+0078）处失败——它回到 row 0 x=244，说明分配不是纯码点顺序。
**页号因此仍未解**；"哪一页墨最多"的探针不具判别力（10 页都是密集 CJK，任何矩形都有墨），已作废。
y 字段低 4 位是亚像素基线（0..3/16 px）、整数部分是行 y，这一读法与 `(y&0xF)<4` 的 21478/21478 一致，
但未被完整密排规则闭合。

## 9. GUI 布局：记录数组已证（2026-11-18，1972 个文件全量）

脚本与原始输出：`build/gui-structure-v1/`（NOTES.md + evidence/8 份）。

### 9.1 头部（恒等式 + 全量计数）

| 偏移 | 语义 | ok/bad |
| --- | --- | --- |
| `+0x00` | `'GUI\0'` | 1972/1972 |
| `+0x04` | 版本 `0x00022715` | **1972/1972** |
| `+0x08` | 文件长度 | 1972/1972 |
| `+0x90` | **尾部 f32 数值池字节长度** `== len − slots[31]` | **1972/1972** |
| `+0x98/+0x9c` | 屏幕 1280×720 | 393/394（反例 `03_title/loading_down.gui` = 400×240） |
| `+0xa4..0x11b` | **30 个 section 偏移**，`0` = 该 section 缺席 | **1972/1972** |
| `slots[0]` | 数据区起点恒 `0x130` | **1972/1972** |
| `slots[23]`（`0x100`） | **恒 0**（空 section） | **1972/1972** |
| `slots[24]`（`0x104`） | **名字块基址** `== max(slots[0..29])` | **1972/1972** |
| `slots[31]`（`0x120`） | **数值池偏移**，`+h[0x90] == len` | **1972/1972** |

**旧笔记的反例被纠正**：`+0xa4` 起"单调递增"确实 0/1972 成立，但**表本身是真的**——`0` 表示缺席，
且 section 的物理顺序与 slot 序号无关。旧笔记当作反例的"`0x100` 处出现 0"就是 `slots[23]`，恒 0。

### 9.2 记录数组（已证）

起点 **`slots[4]`**、**stride 0x14**；字段：`+0x04` = 封闭类型标签（全 eng 语料仅 22 个值）、
`+0x0c` = **相对 `slots[24]` 的名字偏移**、`+0x10` = 数值池字节偏移（类型 1/2 的 **73280/73306 = 99.96%**
是池内合法 4 对齐偏移）。边界反证：`slots[4]−0x14` 不解析 **381/394**，遍历终点不解析 **394/394**。
同名同类型：`ReferenceScaleX/Y/Z`=0x12 **16724/16724**、`PosZ`=0x02 **16724/16724**、
`ResourceId/AnimationId/SequenceId`=0xd/0xb/0x10 各 **4016/4016**。

### 9.3 资源引用（已证，这是原生渲染的关键）

名字块里的反斜杠资源路径**逐条落地到实体：1657/1657 命中、0 失败**。例 `fort_icn.gui` 的
`eng\GUI\99_texture\map\HD_map_icon_GSM_NOMIP` 与紧邻的采样器名 `map_icon_GSM_NOMIP`、
同记录 f32 `1.0,1.0` 与 `1/128,1/256`（= 该贴图 128×256 的 UV 倒数）→ 实体 `.tex` 存在。
**跨语言**：eng vs fre 394 对逐字节 diff，**373/394 只差 `+0x10` 哈希与路径里的 `eng`→`fre` 三字节**
→ 结构与语言无关。

### 9.4 本轮新增观察（父会话核验 `03_title/menu.gui`）

1527 条记录、名字基址 0x8c60、池 0x9310+2304 = 文件长 39952。**前 ~22 条是按字母序的属性字典**
（BlendState … PosX/PosY/PosZ/Priority … Texture/Tiling/VertexColor/Visible/mTextureRect），
其 `+0x10` 取值 **PosX=0 / PosY=4 / PosZ=8 / Priority=12 / Texture=16 / mTextureRect=32**——
这是**节点类内属性块的字节偏移**，不是池偏移。据此**倾向**：记录数组是**节点类定义**，
节点**实例**在另一个 section（30 个 slot 之一），值在池里。**未证**。

### 9.5 未解（明确）

节点实例表与父子层级；池里"位置"与"尺寸"的切片划分；`+0x10` 哈希、`h[0x18]/h[0x1c]/h[0x94]/slots[30]`；
`slots[5..29]` 其余子表（仅 texture descriptor 已识别）。

## 10. GUI 节点树与几何：已解出（2026-11-18，父会话核验）

### 10.1 计数表与 section 步长（已证，eng 394 全量）

**`u32@(0x28+4i)` = section i 的条数**。`0 ≤ L − N·S < 16` 在 slot0..4 上 **394/394**：

| slot | stride | 语义 | `L == N·S` 精确 |
| --- | --- | --- | --- |
| 0 | 0x18 | **命名根节点表** | 278/394 |
| 1 | 0x0c | 未解 | 49/394 |
| 2 | 0x24 | **节点实例森林** | 98/394 |
| 3 | 0x10 | 描述符表（非零道全是小整数，**不是** float 值区） | **394/394** |
| 4 | 0x14 | **每节点属性清单** | 62/394 |

### 10.2 节点树（已证）

slot2 记录：`+0x00` 小整数（未解）、**`+0x04` = 属性条数**（其差分恰等于 `+0x18` 的差分）、
**`+0x08` = next sibling**、**`+0x0c` = first child**（`0xFFFFFFFF` = 无）、`+0x10` = 名字偏移、
`+0x14` = **类名哈希**（up_bg/attention_bg/attention 同哈希；Tex_icon/Tex_bg 同；Pol_down/Pol_bg 同）、
**`+0x18` = 属性段起点（slot4 下标）**、`+0x1c` 节点号。

| 恒等式 | 结果 |
| --- | --- |
| child/sibling 值在范围内或 -1 | **26356/26356** |
| `+0x18` < slot4 条数 | **13178/13178** |
| 每节点最多被引用一次（真森林） | **394/394** |
| 遍历无环 | **0 例** |
| **`roots(slot2) == names(slot0)`** | **394/394** |

即 **slot0 就是命名根节点表，slot2 是完整森林**；命名节点是容器（0 属性），几何在其子节点上。

### 10.3 几何值（已解出，基址按属性类型）

**`+0x10` 是值区字节偏移**（`0xFFFFFFFE/FF` 为哨兵）。值区是**名字块之前那一段连续 section**
（menu.gui：slot27@0x8680 len 256、slot28@0x8780 len 864、slot29@0x8ae0 len 384，首尾相接至名字块 0x8c60）。
**不同属性类型用不同子基址**：PosX/PosY/PosZ → slot27；Size/Color/mTextureRect/Priority/Texture → slot28。

`03_title/menu.gui` 的 `up_bg` 子树实测解出：

| 节点 | PosX | PosY | 说明 |
| --- | --- | --- | --- |
| Tex_icon | **1091** | **676** | 1280×720 的右下角图标 |
| Message | 1118 | 676 | 同一底栏 |
| Null | 1160 | 687 | 容器 |
| Pol_down | 1 | 0 | |
| TexSet_bg | **-80** | **-14** | 略微外扩的背景 |
| Pol_bg | 0 | 0 | |

Size → 24/140/164/156/400，Color → **255/230**（8 位分量），mTextureRect → 104/232/312。

### 10.4 被反驳（写明数据）

- **尾部 f32 池（slots[31]/+0x90）不是属性值区**：294/394 文件池长为 0，但它们的 `+0x10` 并非全 0（0/294）。
- **"PosX 落在 [0,1280] 占 93.8%" 不构成证据**：随机对照 **97.5%**，比随机还差。
- **slot3 不是值区**：其非零道全是小整数（909/910/0x10000），读 f32 全为 0 或 denormal。
- **"字母序属性字典 = 节点类定义"（本轮父会话假设）被反驳**：40.1% 段违反严格递增；198/219 属性签名的每次出现取值都不同 ⇒ 段是**实例**不是类默认值。

### 10.5 仍未解

按属性类型选子基址的**规则**（menu.gui 上经验成立，需全量验证）；`+0x00`/`+0x1c` 语义；slot1；
`h[0x18]/h[0x1c]/h[0x94]/slots[30]`；`Texture` 值（22/255 等）→ 贴图路径的索引机制。

## 11. GUI 值池规则已证 + 离线转换器可用（2026-11-18）

脚本与证据：`build/gui-layout-v1/`（`gui2json.py` 转换器本体、`verify.py` 对照实验、`json/` 五个 title 文件输出、`evidence/`）。

### 11.1 值区只有两个子池，按**类型标签的值宽度**选池（已证）

| 子池 | 位置（menu.gui） | 宽度 | 用于 |
| --- | --- | --- | --- |
| 标量池 | slot27 @0x8680 len 256 | **4 B** | PosX/PosY/PosZ/Priority/Font… |
| 向量池 | slot28 @0x8780 len 864 | **16 B（f32×4）** | Size/Color/mTextureRect（type `0x04`/`0x104`） |

`0x11`(bool)/`0x12`(enum) 的值**内联**在记录里，不入池。

**与锚点无关的尺寸闭合（独立强制）**：4 字节偏移装进 slot27 **394/394**、装进 slot28 仅 388/394；
16 字节偏移装进 slot28 **394/394**、装进 slot27 仅 **24/394**；`len(slot28)` 恰等于最大 16 字节偏移 **319/394**。

**外部锚点 + 双随机对照**（394 文件，解码器即转换器本体，只换选池钩子）：

| 锚点 | 按类型宽度（已证） | 单基址 slot27 | 随机池 | 随机偏移 |
| --- | --- | --- | --- | --- |
| `Texture` → 描述符 id 命中 | **99.2%**（0 bad，45 个 0xFFFFFFFF=无贴图） | 99.2% | 49.1% | 5.2% |
| `mTextureRect` 落在**真实贴图**内 | **99.4%** | 52.4%（严格 **14.0%**） | 82.4% | 93.7% |
| `Color` 四分量 ∈[0,255] | **100.0%** | 25.5% | 62.6% | 69.8% |
| 矩形宽高 == Size×Scale | 61.4% | **0.2%** | 29.3% | 3.7% |

（`PosX∈[0,W]` 一栏各法皆 ~87%，**已判为弱判据，不作证据**。）

### 11.2 贴图描述符表（已证）

stride **0x40**，槽号在 **slots 9..17** 之间别名（按文件变化；menu.gui 不在 17）。
字段：`+0x00` id、`+0x0c` = (u16 w, u16 h)、`+0x20/+0x24` = **1/w, 1/h**、`+0x2c` 资源路径、`+0x30` 采样器名。
`Texture` 属性值 == 描述符 id（99.2%）。

**父会话独立交叉核验**：menu.gui 的 5 个描述符宽高与**另一条独立管线**产出的贴图清点
（`build/ui-tex-census-v1/census2.json`）**5/5 完全一致**，且 uv_scale 是精确倒数：
512×512→1/512、512×256→1/256、1024×1024→1/1024、2048×2048→1/2048。

### 11.3 其它已证

- **`slot2 +0x04` 低字节才是属性条数**（高字节另有涵义，705/13178 非零）；节点段按 `(attr_start, count&0xFF)`
  **严格铺满 [0, 上界)，394/394**。
- `mTextureRect` = **(x0,y0,x1,y1) 纹素坐标**，可翻转（x 翻 185 例、y 翻 125 例）。

### 11.4 端到端样例（`03_title/menu.gui`，屏幕 1280×720）

| 节点 | pos | size | color | 贴图 / rect |
| --- | --- | --- | --- | --- |
| Tex_icon | (1091, 676) | 24×24 | 255,255,255,255 | HD_window_BM_MQ_NOMIP，rect [104,40,128,64] |
| Message | (1118, 676) | 140×38 | 255,255,255,255 | — |
| Pol_down | (1, 0) | 164×28 | **0,0,0,110** | — |
| TexSet_bg | (-80, -14) | — | 255,255,255,255 | HD_lobby00_BM_NOMIP 512×512 **BC3** |

**自洽闭合**：Tex_icon 的 rect 宽高 128−104=24、64−40=24 **恰等于其 size 24×24**。

### 11.5 明确的保留（转换器自己也记录了）

- **尾部属性记录未解码**：menu.gui 的 slot4 有 **1349** 条，映射到 slot2 节点的只有 **909** 条，
  **440 条尾部记录不属于任何节点**，未解码。"0 未解"指的是**已映射属性**，不是全部记录。
- **PosX/PosY 是父相对还是屏幕相对：未证**（渲染前必须定）。
- `slot2 +0x04` 高字节语义未解（转换器输出为 `count_extra`）。
- `slot1`、`h[0x18]/h[0x1c]/h[0x94]/slots[30]` 仍未解。

## 12. main 里的 GUI 类注册表 + NSO 取段工具（2026-11-19，实测）

### 12.1 工具（已固化，Git 跟踪）

`tools/aot/nso_dump.py` 读取 NSO 的一个段，或打印该段的可见字符串并附 **guest 地址**：

```
build/vita-aot-deps/python-v1/bin/python3 tools/aot/nso_dump.py \
  --nso references/repacks/switch_pack/updated/exefs/main --segment ro --strings --grep cGUI
```

段框取法（已实测 main）：`magic@0x00`、`flags@0x0C`（位 i=该段 LZ4-block 压缩）、
段 i = `{file_off, mem_off, size}` 在 `0x10+0x10*i`、bss 大小 `@0x3C`、BuildID `@0x40`；
**压缩段的压缩数据到下一段的 file_off 为止**（最后一段到文件尾）——LZ4-block 解压必须给这个精确长度，
给错就报 corrupt input。main 实测：text `0x00000000/0x13f1dec`、ro `0x013f2000/0x33c6fa`、
data `0x0172f000/0x11bd78`，三段全压缩。fail-closed：魔数/长度/越界/缺 lz4/`--out` 已存在全部具名拒绝。

### 12.2 已证事实：GUI 框架类名在 main 的 .ro 里，共 36 条

完整转储（地址 + 原文，逐字）：`docs/evidence/vita-faithful-port-v1/gui-name-pool-v1/main-ro-cgui-strings.txt`。
地址在四个连续池：`0x015563xx`、`0x01569bxx`、`0x01577bxx–0x015781xx`、`0x015826xx`。

| 层 | 类名（全部，逐字） |
|---|---|
| 顶层 | `cGUIObject`、`cGUIInstance`、`cGUIVariable`、`cGUIMessageAnalyzer`、`cGUIFontFilter` |
| Obj | `cGUIObjRoot`、`cGUIObjNull`、`cGUIObj2D`、`cGUIObjPolygon`、`cGUIObjTexture`、`cGUIObjTextureSet`、`cGUIObjMessage`、`cGUIObjText`、`cGUIObjColorAdjust`、`cGUIObjScissorMask`、`cGUIObjTexWithParam`、`cGUIObjBlendTextureSample`、`cGUIObjFreePolygon`、`cGUIObjChildAnimationRoot` |
| Inst | `cGUIInstRoot`、`cGUIInstNull`、`cGUIInstScissorMask`、`cGUIInstAnimation`、`cGUIInstAnimVariable`、`cGUIInstAnimControl`、`cGUIInstAnimWithParam`、`cGUIInstMessage`、`cGUIInstText` |
| 变量 | `cGUIVarInt`、`cGUIVarFloat` |
| 字形滤镜 | `cGUIFontFilterShadow`、`cGUIFontFilterBorder`、`cGUIFontFilterShading`、`cGUIFontFilterGradationOverlay`、`cGUIFontFilterTextureBlend` |

两点与本项目已解出的 .gui 结构**互相印证**：

1. 本项目的节点类别（Texture / TextureSet / Polygon / Message / …，见 §10–§11）与 `cGUIObj*` 一一对应；
   `cGUIVarInt`/`cGUIVarFloat` 正对应 §11 的值池类型标签（整数标量 vs float）。
2. **`cGUIInstText` / `cGUIObjText` 存在** ⇒ 框架确有文本实例类；这与"标题流程 4 个根里没有任何文本节点"
   （已实测）并不矛盾：标题流程不用文本，不代表菜单/其它界面不用。

### 12.3 方法与一个负面结果（避免重复踩）

生成的 AOT C **不含字符串字面量**，所以只能按 **guest 地址**回追代码。实测：`cGUIObject` 的地址
`0x01556320` 在 `build/mhgu-gen/switch-1.4-v238/main/*.c` 中**作为字面量出现 0 次**，`.data` 段里
也**没有**指向它的 4 字节指针。⇒ 名字多半以 `基址 + 偏移` 拆分形式或被哈希引用；
下一条可用线索是这四个池地址的**减法/加法形式**与哈希表。**未确定，不要当成已定位。**

### 12.4 仍未解（本轮目标，不粉饰）

- `ControlPoint` 枚举（menu.gui 取值 `0×31 / 4×2 / 5×3`，`logo_bg`=5）语义未解。
- §11 缺口不变：**PosX/PosY 是父相对还是屏幕相对未证**；440 条尾部属性未解码。
- 6 个有纹理但无 Size 的节点（`TexSet_bg`、`TexS_bg00`、`TextureSet01`、`TexS_bg02`、`Tex_bg2`、`TexS_bg`）
  原版如何取得尺寸未解。

## 13. 节点类 id = 类名 CRC（已证 9/9），并纠正两处坐标系错误（2026-11-19，父会话独立复算）

### 13.1 规则（可用于任何 .gui）

```
class_id = (crc32(class_name) XOR 0xFFFFFFFF) & 0x7FFFFFFF      # poly 0xEDB88320, init 0xFFFFFFFF, 不取反
```

对 `03_title/menu.gui` 与 `03_title/title_flow.gui` **全部 9 个类组 9/9 命中**，未知类 `[]`；
每类的 `attr_count` 是**单一常数**：Root 0 / Null 15 / TextureSet 17 / Polygon 18 / Texture 22 / Message 33。
机器可读核验：`docs/evidence/vita-faithful-port-v1/gui-class-ids-v1/class-id-verification.json`。
工具已接：`tools/mhxx/gui2json.py` 输出 `class_name`，未知类进 `unresolved.unknown_class_ids`；
`tools/vita/make_menu_pack.py` 按类剔除（未知类直接拒绝）。

menu.gui 组成（类名由规则定名，非按名字前缀猜）：

| 类 | 节点 | 有 Size | 含义 |
|---|---|---|---|
| `cGUIObjTexture` | 24 | 24/24 | 贴图四边形 |
| `cGUIObjRoot` | 21 | 0/21（属性数=0） | 根组：静态文件里**没有任何位置** |
| `cGUIObjTextureSet` | 6 | 0/6（类表里无 Size 项） | 图集选择器，尺寸来源**未解** |
| `cGUIObjMessage` | 5 | 5/5 | 文本节点（`Font/FontSize/FontFilter*/LetterSpace/LineSpace/TextDirection/UseRuby`） |
| `cGUIObjNull` | 4 | 0/4 | 空容器 |
| `cGUIObjPolygon` | 3 | 3/3 | 纯色多边形 |

推论（重要，纠正了此前的记录方式）：**"没有 Size"是类的属性表决定的，不是数据缺失**；
21/21 根节点属性数为 0 ⇒ 根组在屏幕上的位置**只可能来自运行期**，本项目的"居中"是替代而非还原。

### 13.2 坐标系（追码必读，之前据此写下的结论已复核）

`MAIN_BASE = 0x00200000`（`src/aot/include/rt.h:36`）。
**生成函数名 `f_X` 的 X 就是 guest 地址**；`tools/aot/nso_dump.py` 打印的是 **NSO 内偏移**，
换 guest 要 `+0x200000`（实证：raw `text+0x24` = `e92d4830` = `push {r4,r5,r11,lr}`，与生成体一致；
raw `0x0..0x23` 是 MOD0 头）。

- 复核结果：GUI 名字池地址在**两种坐标系下都搜**（生成 C 字面量 + `.data` 4 字节指针）仍是 **0 命中**
  ⇒ §12.3 的负面结果成立，但此前只验了一种坐标系，现已补齐。
- **撤回**一条随报告引入的说法："AOT 树里有约 9,627 个落在 .ro 的幽灵函数"。按 guest 坐标系实测：
  生成函数 205,758 个，全部 `< 0x15f1dec`（text 末），落在 .ro/.data guest 区间的为 **0**
  ⇒ 那是把 NSO 偏移当 guest 地址造成的，不存在幽灵函数。

### 13.3 标题菜单的文本：原版**不带**文案（已证）

`03_title/menu.gui` 的 5 个 `cGUIObjMessage` 节点带完整文本样式属性，但**没有** `Text` / `MessageId` /
`MessageIndex` ⇒ 字符串由**运行期**设置（`MessageId`+`MessageIndex` 才是 GMD 绑定，本屏未用）。
`title_flow.gui` 连文本节点都没有（4 Root + 4 Polygon + 4 Texture）。
这里没有 **静态** GMD 绑定，不代表原版不读取 GMD：主菜单帮助栏由原版代码在运行期选择消息（见 §14）。
直接把 GMD 字符串拼到离线 quad 包不是还原；应保留原版选文案、字形排版和选择逻辑。
字形来自预烘焙图集 + 每码位表 `fre/GUI/02_common/font/font_festa.gfd`，实测
`429,662 = 102 + 21,478 × 20` 字节（表头 + 记录数闭合）。

### 13.4 坑：启动屏贴图的**像素**随语言变（不是路径）

本意初稿写的是"pack 纹理表存资源路径，换语言改路径" —— **错了，已实测纠正**：pack 里**没有任何路径
字符串**（头 36B + 纹理表 + quad 表 + payload，无名字区）。真正的差异在**像素**：同一屏用 `eng/` 与
`fre/` 各构一次 `attention_bg.menupack`，两份**表区一字不差**（纹理条目 `2048x1024 fmt=BC3
payload=2,097,152B @160`），而差异 **58,100 字节全部落在 payload 区间 [160, 2097312) 内，范围
[198285, 956717]**；`capcom_logo` 与 `caution2_bg` 则两种语言**逐字节相同**。
⇒ **启动屏把文字烙在贴图里，换语言就换像素**（与 §13.3 “提示烙在贴图中”一致）。
本项目交付固定用 **eng**（与原版启动链 `warning_eng.arc` / `title_eng.arc` 一致）；eng 重建的
5 个包与 res-v6 交付成员**逐字节相同**，且全部通过 `verify_menu_pack.py`。

### 13.5 仍未解（不粉饰）

1. `ControlPoint` 的 0/4/5 语义（已知：只属于 2D 对象类，TextureSet/Root 无此项；且**不是**矩形平移锚点——
   `logo_bg` 的 1280×720 全屏 quad 取 5，而两个同心小多边形也取 5，两者对锚点的要求互斥）。
2. `cGUIObjTextureSet` 的尺寸来源（其 `Texture` 值 32/7/12 是描述符 id，**不在**已定位的 5 条描述符内）。
3. 根原点的运行期来源（候选：标题画面代码 / `cGUIInstAnimation`）。
4. 父链变换的算式与代码区间；`Reference*` 三个继承开关的语义（menu.gui 上全为"继承"，不产生分支）。

## 14. 原版标题运行期接缝（MHGU 1.4.0，ARM32）

以下表中的地址是 **main 的 guest 地址**，排查原 NSO 指令时减 `0x200000`。它们是静态证据，不是 PSV 到达记录。

| 接缝 | 证据与使用边界 |
| --- | --- |
| 标题控制 | 原版标题对象 `0x87b544` 读 `this+4` 的低字节，进入 32 状态分派（含厂牌、片头、主菜单）。`0x87d704–0x87d70c` 以 `this+0x600`、count 5 调 `0x74edec`；`0x87d820` 调原光标 update `0x74ee98`。基准 [title-menu.md](../../references/MHGURecomp/docs/research/title-menu.md) 另有主菜单状态 `0x11`、运行期帮助文案及按键观察。`menu.gui` 的上层标题板不等于五项主菜单，不能以 quad 数量定义菜单。 |
| 类注册 | `0xc56bf0` 使用 `LDR literal` 后的 `ADD r1,pc,r0`，得到 `cGUIObject`；紧跟 `BL 0x9aedcc`。`0xc56db4` 同法得到 `cGUIObjTexture`；`0xd81350` 得到 `rGUI`。§12/§13 的绝对值无命中不排除这类 PC 相对引用。 |
| `rGUI::Load` | 构造 `0xd7f1d4` 安装实例 vptr `0x1994c9c`（由 GOT 解出）；slot `+0x2c` 为 `0xd7f380`。从原 stream 的 vptr `+0x4c` 取长度、`+0x34` 读进对象自有 `this+0x64`，检查 `GUI\0`、`0x00022715`，再调 `+0x40` 解析。不重建 GUI 对象。 |
| `rGUIMessage::Load` | 构造 `0xd83750` 安装实例 vptr `0x1994df4`；slot `+0x2c` 为 `0xd839a8`，经原 stream 读取 `GMD\0`、`0x00010302` 等 CPU 数据。维持原消息选择逻辑。 |
| `rTexture::Load` | 构造 `0xd512f8` 安装实例 vptr `0x19936dc`；**实际** slot `+0x2c` 为 `0xd51464`，读 `TEX\0`。早期资料将旁邻 DTI 表后面的 `0xd520f8`（检查 `DPPH`）误作 `rTexture::Load`；按构造函数写入的实例 vptr 复核，不沿用该归属。 |
| 原版绘制 | `cGUIObjTexture` 的类注册可追到 `0xc4f550` 构造；其 vptr `0x198fcc8` 的 slot `+0x3c` 指向 `0xc4fc9c`。后者从实时实例取资源和状态，走 `0xc4feb4`／`0xc50290`，`0xc50234` 向引擎绘制上下文提交四顶点。布局、UV、纹理身份、blend/裁剪与帧边界须追到同一批次后交给原生 GXM；该点不是已接好的渲染器。`0xc3f8c4` 是已知的**字形**写出函数，不代表整张标题画面，不用纯色冒充纹理或字形。 |

**离线 CPU 成员**：`native_cpu_resources.py` 严格 inflate，再检查上述 GUI/GMD magic、版本与最小头
（GUI `0x130`、GMD `40` 字节）；原 80 字节 ARC 表条目仍是 MRSC v1 的 key，kind 3/4 分别是
`rGUI` `0x22948394` / `rGUIMessage` `0x242bb29a`，上限均 16 MiB。成员原字节不变，仍交给原版解析器。
`warning_eng.arc` = 1 GUI + 1 GMD + 4 TEX；`title_eng.arc` = 10 GUI + 12 GMD + 19 TEX。
目前只出 24 条 GUI/GMD CPU 记录（23 个唯一 payload）；两份索引保持 inactive，不能以解析器存在声称标题可用。
TEX 仍须离线转换并绑定到原版纹理身份，使用原生 `sceGxmTextureInitSwizzled`；不将原 Tegra 像素冒充 GXM 数据。

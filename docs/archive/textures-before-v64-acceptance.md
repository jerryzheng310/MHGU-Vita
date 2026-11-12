<!-- HISTORICAL SNAPSHOT: NOT CURRENT INSTRUCTIONS. Original docs/textures.md before v64 acceptance consolidation. Relative links in the original body resolve from docs/, not docs/archive/. Current route: ../textures.md. Original SHA256 13181bc4602ac801386e786e719e9d87bc37b668d102337f843db2e8a3e663a7 -->

# 纹理路线

纹理必须先区分**压缩格式**与**存储排列**。当前BC1/BC3可保留原始压缩块供GXM UBC1/UBC3采样，
无需重新编码；存储排列则需两步：**Tegra blocklinear → tight linear中间态 → GXM块级Swizzled上传态**。
实机不接受当前UBC Linear描述符，不能把中间线性块直接当GPU布局，也不能以模拟器rc0证明支持。
BC4/BC5/BC7不包含在当前场景支持范围。

**来源分类**：旧v53日志确认来自模拟器，旧“真机通过”口径撤销。
后续用户明确新v55的aot.log来自PSV、aot1.log来自模拟器：实机进main／GXM，但白BC1及首张BC3 InitLinear返回805b0009，未显示3D。
见[真实UBC故障与修正](evidence/vita-ubc-hardware-v1/README.md)；[旧来源更正](evidence/vita-launch-v54-v1/README.md)保留。

## 当前有效的场景纹理路径

- `vertex_layout.py`按完整FVF读取MFX声明的UV0（f16×2），不再用相关度猜法线／骨编号为UV，
  不覆盖成球面或planar UV；保留负UV和大于1的铺砖坐标，不无证据翻V。
- `mrl_bind.py`按每材质的MRL主色槽选sheet，含龙body的832 B参数块`+0xA0`字段；
  不再把`em071_02_BM`贴遍全龙，身体主色为`em071_01_BM`。
- `tex_blocklinear.py`按512 B GOB与16 B sector位序搬运BC块，完整mip表按padded字节数校验；
  只上传去块后的level0。当前源两包51张图／487个mip通过大小与映射检查，BC块内容不改。
  block-height基准log2=4由本批内容跨mip相关性复算支持，不是从TEX头直接读出的全游戏通用参数。
- `tex_gxm.py`将每个原始4×4 BC块按GXM Morton顺序搬运（row偶位、column奇位、矩形长轴bands），
  inverse逐字节等于原线性中间态；46张图的角色bits不变，仅添加layout bit3=8。只上传level0，不重编码。
- GXM资产只使用`TextureInitSwizzled`，数据来自已映射的staging base+offset，先作布局／边界检查；
  不试Linear、不把失败资产换白块。白utility为RGBA8，仅供辅助图形。场景REPEAT、UBC1/UBC3 ABGR保留alpha。
  透明规则不是“所有BC3都混合”；完整材质alpha／雾／光照、mip过滤等仍未还原。
- Scene55实机失败后显示的“ROMFS IS EMPTY”是旧预烘焙错误图，入口没有ROMFS检查。
  Scene56错误屏真正渲染传入的阶段／纹理／SDK rc，本地校验注明未调用SDK。
- Scene56实机46张Swizzled初始化均0，暂存地址正确，但LCD提交因物理不连续失败；Scene57不再报该错误却被用户确认全黑。
  Scene59 PSV仍黑、模拟器正常却同报清屏采样，旧回读不能单独证明原生GPU无输出。
  Scene60 Fill RAW32请求被实机UNSUPPORTED拒绝，校准未成立；Scene61仅将Fill改为目标一致typed ABGR，Copy仍RAW32。
  v61实机绿块可见且1024/1024回读一致，控制链路通过，原3D仍黑。v62只加独立自写无纹理／uniform青三角，原shader不改。
  v62实机该青三角也可见且左上采样读回FFFFFF00；独立3D控制有正向证据，原场景仍不可见，不扩大成全帧零像素证明。
  v63错误容器假设导致本地拒绝container14、首帧SCENE FAILED，已撤回。v64从v62基线只改逐Draw uniform预留／消费，
  无新资源／shader／标记，不重映射container14；原VS／FS重新离线编译与旧GXP／内嵌头逐字一致，没有据此猜改纹理或shader。
  纹理工具／header／完整pack仍与v56相同；**初始化成功或校准标记通过都不等于纹理画面验收**。
  见[逐Draw生命周期](evidence/vita-uniform-lifetime-v1/README.md)、[离线核对](evidence/vita-original-shader-audit-v1/README.md)、[v63回归撤回](evidence/vita-uniform-path-v1/v63-regression-capture-v1/README.md)、[独立3D控制](evidence/vita-triangle-calibration-v1/README.md)、[typed Fill校准](evidence/vita-calibration-v1/README-v61.md)、[UBC证据](evidence/vita-ubc-hardware-v1/README.md)。
  以下容量账保留原口径；§7以后是历史探针记录，不是当前实现规范。

## 1. 结论

- **世界纹理必须压缩**。未压缩 A8B8G8R8 在最重场景模型下是 284.7 MiB，超 80 MiB 预算 3.6 倍；
  只有把世界档位降到约 192 像素边长（线性分辨率降到 3/8）才勉强进预算，届时字与贴图都不可用。
- **A8B8G8R8 的用武之地是 UI／字卡／首帧调试**：它是 GXM 核心格式（`A8B8G8R8` 就是
  `U8U8U8U8_ABGR` 的 legacy 别名），不需要扩展初始化标志，且本项目现有 GXM 菜单的字体图集
  已经用 `U8U8U8U8_RGBA`＋`sceGxmTextureInitLinear` 在跑。
- **压缩候选只有两个能进预算**：PVRTC4（35.7 MiB，余 44.3）与 UBC3 直通（71.2 MiB，余 8.8）。
  ETC1扩展路径在旧日志中失败（`sceGxmInitialize` 返回 `0x805b0003`）；日志硬件来源尚未独立核实，
  不据此判定实体PSV的格式能力。当前实现未启用ETC1。
- **当前采用**：BC1/BC3原始压缩块离线去Tegra块序、再转GXM块级Swizzled后走UBC1/UBC3，不重新编码；
  原始贴图、正确UV和材质绑定是否匹配由用户实机确认，不能以Draw rc0替代。PVRTC4仅为历史候选，未启用。

## 2. 显存预算

| 项 | 值 | 来源 |
| --- | --- | --- |
| CDRAM 分区预算 | **112 MiB** | 真机崩溃转储 `BUDGET_INFO`（两次一致） |
| 渲染目标／深度／GXM／上传暂存预留 | 32 MiB（保守） | 未逐项实测；16 MiB 时纹理得 96 MiB |
| **纹理预算** | **80 MiB** | 112 − 32 |

960×544×4 的一个色彩面是 2.09 MB，色＋深一对 4.18 MB；4× MSAA 会把一对推到 16.7 MB，
纹理预算压到 82 MiB 以下，因此 MSAA 关闭，单点定义在 `src/platform/vita/render_config.h`。

## 3. 场景容量（实测账本，非估算）

模型：最重 stage 1 ＋ ev 1 ＋ shell 1 ＋ ui 1 ＋ 玩家 4 ＋ 猫 4 ＋ 怪 4 ＋ 武器 4 ＋ NPC 5
＋ quest 1 ＋ facility 1 ＋ 语言包 1，按内容去重 —— **554 张、74.6 Mpx（含完整 mip 链）**。
数字来自 `build/mhgu-etc1/corpus-v1/manifest.jsonl` 的逐张 `color_bytes`/`alpha_bytes`。

| 格式 | 512／960 档 | 相对 80 MiB |
| --- | --- | --- |
| A8B8G8R8（4 B/px） | **284.7 MiB** | 3.6 倍，装不下 |
| UBC3 直通（1 B/px，含 alpha） | 71.2 MiB | 通过，余 8.8 |
| UBC1 不透明 ＋ UBC3 带 alpha | 55.1 MiB | 通过，余 24.9 |
| PVRTC4（0.5 B/px，含 alpha） | **35.7 MiB** | 通过，余 44.3 |
| PVRTC2（0.25 B/px） | 17.8 MiB | 通过，余 62.2 |
| ETC1 颜色图 | 35.6 MiB | 格式不可用（见 §5） |
| ETC1＋alpha 双图（alpha 实测 30.1%） | 55.1 MiB | 格式不可用（见 §5） |

PVRTC 要求 2 的幂边长：语料里 392 张 960×960 的 UI 贴图需按 1024 计，表内已含这点（+0.3%）。
数字按内容 sha 去重、档位取转换器实际输出；最重组合的选取口径与 `vram_plan.py` 相同。

## 4. 档位

| 类别 | 边长上限 | 理由 |
| --- | --- | --- |
| `ui`、常驻字卡 | 960 | 面板宽，界面与文字按 1:1 显示 |
| `shell` | 512 | 实测其最大成员是 `effect\base\*_HQ_NOMIP`，属特效图集 |
| 其余（player／enemy／otomo／weapon／stage／village／ev／npc／facility） | 512 | 世界中多数表面是缩小采样，mip 链照常离线生成 |

档位是**构建期**账本的输入：转换器输出逐张确切字节 → 场景清单求和 → 超预算即构建失败。
运行时加载器只做等值校验（实际申请与清单不符即中止并报差值）。

## 5. 格式事实（VitaSDK 与本机实测）

| 格式 | 枚举 | 扩展标志 | 本机真机证据 |
| --- | --- | --- | --- |
| A8B8G8R8 | `SCE_GXM_TEXTURE_FORMAT_A8B8G8R8` = `U8U8U8U8_ABGR`（`psp2/gxm.h:856`） | 不需要 | 未单独测；同一族的 `U8U8U8U8_RGBA` 线性图集与 `A8B8G8R8` 色彩面／显示格式已在用 |
| PVRT4BPP／PVRT2BPP | `0x81000000`／`0x80000000`（`gxm.h:485-486`） | 头文件无注解 | **无**（无编码器，从未上机） |
| PVRTII4BPP／PVRTII2BPP | `0x83000000`／`0x82000000` | 头文件无注解 | 无 |
| UBC1／UBC2／UBC3 | `0x85000000`／`0x86000000`／`0x87000000` | 头文件无注解 | `TextureInitSwizzled(UBC3_1BGR)` 返回 0；`sceGxmDraw` 返回未公开码 `0x805b001f`，v34 用 CDRAM 暂存后待判 |
| ETC1 | `0x84000000`（`gxm.h:489`） | **需要** `EXTENDED_FORMAT` | `sceGxmInitialize` 带 DEFAULT 与 `EXTENDED_FORMAT` 被拒 `0x805b0003`；DEFAULT 上下文下调用 ETC1 初始化会直接崩进程 |

纹理对齐常量 `SCE_GXM_TEXTURE_ALIGNMENT = 16`；`SWIZZLED` 要求 2 的幂边长（`gxm.h:879`），
`SWIZZLED_ARBITRARY` 与 `LINEAR_STRIDED` 不受此限。`sceGxmInitialize` 的 `parameterBufferSize`
文档下限是 `0x40000`，真机驱动要求 1 MiB（`0x40000` 实测返回 `0x805b0017`）。

## 6. 转换与存储

现成产物（ETC1 口径，编码器可替换）：

| 项 | 值 |
| --- | --- |
| 唯一贴图 | 22,289 张，成功 22,163，未解 126（109 个 stage `_CM` 头变体 ＋ 17 个稀有格式） |
| 颜色／alpha 字节 | 1,549,782,952 ＋ 666,842,656 = **2,216,625,608 B（2.06 GiB）**，33,059 个 blob |
| alpha 实际份额 | 30.1%（名字法 0.122 低估 2.5 倍，字卡 100% 带 alpha） |
| 源 payload | 8,020,623,592 B（7.47 GiB，BC 原字节） |

同一语料换成其它格式的磁盘代价：PVRTC4 ≈ 1.45 GiB；A8B8G8R8 = **11.55 GiB**
（资源 ZIP 会从 14.6 GB 涨到约 24 GB）；UBC 直通 ≈ 源 payload 中被降档部分重编后的体积。
ux0 按 30 MB/s 计，一个最重场景的上传时间是 PVRTC4 1.3 s、ETC1+alpha 1.9 s、A8B8G8R8 10 s。

运行时布局：`ux0:/data/mhxx/etc1store/`（`manifest.jsonl` ＋ 两字符分片的 `blobs/`），
扫描器 `src/platform/vita/etc1_store.c` 逐条核对名字与精确字节数，不信任清单。

## 7. 早期 UBC3 直通探针（历史记录）

内嵌一张原版 BC3（`enemy\em071\em071_00\mod\em071_02_BM`，256×256，65,536 B），
不依赖 store／romfs／转换产物；`gxm_menu_show_ubc()` 画一张 quad 加一行字，L+R+Start 退出。

| 轮 | 现象 | 根因 | 修复 |
| --- | --- | --- | --- |
| v26 | `0x805b0017` DRIVER | 参数缓冲小于驱动要求 | 0x40000 → 1 MiB |
| v29 | `0x805b0003` INVALID_VALUE（顶点程序） | 属性 `regIndex` 硬编码 | 查程序自己的参数表（实测 `in_pos=0 in_uv=4`） |
| v30 | `0x805b0005` INVALID_ALIGNMENT | 内嵌数组在 `.rodata`、地址尾数 `0x…14` | `aligned(0x1000)` |
| v31 | `0x805b0006` NOT_WITHIN_SCENE | uniform 在 `BeginScene` 外预留 | 预留与上传挪进 scene 内 |
| v32 | `0x805b0003` INVALID_VALUE（BeginScene） | 色彩表面只读映射、RT 驱动块自管、自建 `validRegion` | 读写映射、`driverMemBlock=-1`、`validRegion=NULL` |
| v33 | `0x805b001f`（Draw） | 纹理数据指向 `.rodata`；Draw 失败未关 scene 导致之后 `0x805b0007` 刷屏 | BC3 字节 memcpy 进 CDRAM；新增 `gxmm_scene_abort()` |
| v34 | 待回 | — | 同上 |

### v35／v36：怪物站在地图里的场景（历史构建）

单张贴图不足以判"路线可用"，所以 v35 把**真实几何**也搬了上来：

- `tools/mhxx/ubc_pack.py` 从 romfs 直读 arc：怪物 `enemy/em071_00.arc` 的 `mod\em071_00`
  （69 prim／10,512 顶点／10,385 三角形，s16@1/256 位置）与 `em071_02_BM`（BC3 256²）；
  地图 `stage/m17d/a01.arc` 的最大 MOD（45 prim／40,930 顶点／34,224 三角形，f32 位置，
  由 45/45 的 144 字节变换块 bbox 精确匹配确定）与 `m17a01d-kabe2_BM`（BC3 1024²）。
  UV 逐 prim 评分（s16/u16/派生），选择与分数写进 `manifest.json`。
- 产物 `build/vita-ubc-scene/pack-v1/pack.bin`（2,617,344 B，sha256 `934c03f3…`）＋生成的
  `src/platform/vita/scene_pack_data.h`（16.4 MB C 头，**不进 Git**），纹理只取 level 0 原始 BC 字节。
- `src/platform/vita/gxm_scene.c` 自建一条 3D 管线（复用 native_gxm 与既有 GXP）：UNCACHED 块承载
  顶点／索引／纹理，S8D24 平铺深度面，960×544 RT，相机固定，两个 mesh 各一次 `sceGxmDraw`。
  纹理布局**两种都试**：`sceGxmTextureInitLinear`（与直通字节一致）优先，失败再试
  `sceGxmTextureInitSwizzled`，两个 rc 都进日志——设备读数直接说明这台机器认哪种。
- **v36/v37/v38 场景**：怪物缩放到 0.30 模型单位、**站在地图中心附近最高的地表顶点**上（地图归一化
  最长边 2.0），不再左右并排；地图纹理改用地面图 `m17a1d-jimen_BM`（BC1 1024²，走 UBC1）；
  相机以怪物中心为轴，右摇杆偏航／俯仰，**不设帧预算、不自动退出**（L+R+Start 退出）。
- 这一版修掉三个已实测的缺陷：①入口没有调用 `sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG)`
  （输入 HLE 不在这条入口上跑），摇杆字节保持中位 ⇒ 相机不动；②落地点原本取整块地图的**全局最低**
  顶点，而地图中心是高地 ⇒ 怪物埋进地里；③相机目标与 `model_bbox` 用列主序索引去读**行主序**模型
  矩阵 ⇒ 目标点忽略平移、镜头对着原点而不是怪物。
- 验证包：`build/vita-vpk/experimental-v75/MHGU-Scene38.vpk`，77,146,522 B，
  sha256 `ab4982ab…`，TITLE_ID 仍 `MHGU00071`（覆盖安装）；资源随 eboot 进 VPK，这是诊断件的
  例外，正常交付仍是程序 VPK ＋ 独立资源包。
- 判读：日志出现 `[gxm-scene] tex0/1 init linear rc=0x0` 且屏上能认出怪物与地面 ⇒ UBC3/UBC1 路线成立；
  `linear` 非 0 而 `swizzled` 为 0 ⇒ 路线成立但需要摆块序；两者都非 0、或 `mesh%u draw rc=` 非 0
  ⇒ 该格式在此硬件被挡，按 §1 的推荐转 PVRTC4。

### 骨骼与动画：格式已部分解出（v39 研究结果，未上机）

关卡文件里确有动作数据：`enemy\em071\em071_00\mot\em071_00_{0,1,2,3}` 是 LMT（1.86 MB／0.41 MB／
2.42 MB／1.70 MB），另有 `_cam`（LCM）。LMT 头是 `LMT\0` + `+04 u16 0x43` + `+06 u16 0x5e` + 0x40 步长的
偏移表，容器形状与 3DS LMT 同族。但**动画曲线语义（关节通道、关键帧、插值）没有解出来**，
MOD 的关节表（20 条 × 32 B）与蒙皮包（132 条）字段也只证到"存在与计数"，没有证到布局。
本轮不做"看起来在动"的假动画，但把格式解到了可施工的程度（工具 `tools/mhxx/mod_skin.py`、
`tools/mhxx/switch_lmt.py`，各自带 `--selftest`）：

- **骨架（已证）**：MOD `0x84` 起是 **24 B × 56 的节点表**（u8 id／u8 父索引|255／u8 twin／u8 0／
  f32 半径／f32 |localT|／f32 localT xyz），单根、父索引 < 自身、深度 8；紧随其后的 **64 B × 116
  矩阵表**＝56 局部（I|localT）+ 56 世界（diag(1904.6747)|bboxMin−Σchain）+ 4 个 NaN 块；
  字节预算闭合（`0x84+24·56+64·116 = 0x22c4`），**不存在 132 条 envelope 表**（`+0x24=132` 是常量）。
- **蒙皮（部分已证）**：只有 stride 20 / vtype 0xC4 的 12 个 prim 带每顶点 `4×u8 节点 id@+8` +
  `4×u8 权重@+12`（1,468/10,512 顶点，权重和恒为 255，节点 id 全在该 prim 的 block 组内）；
  其余 57 个 prim **没有权重字节**，其变形走每 prim 的 144 B 块（语义未与节点树挂钩）。
- **动作（容器已证，只有一种轨道解出）**：LMT 表在 `+0x08`（94 项），记录 `0x40` 步长、64 项
  motion、每帧数 33..499、`+0x0C` 是循环帧或 `0xFFFFFFFF`（44 处非哨兵），每条 motion 后固定
  `0x140` 字节尾；轨道标记 `type | (node_id << 24)`。**`0x06` 轨道已解**：4×signed 14-bit
  四元数/4096 + 8 位标志（164,152 样本，`|q|²−1` 最大 0.000826）。
  未证：占 5,491 条的 `0x0E`（3×int16）语义、`0x0B/0x0C` 的 4 字节字、`0x0F`；**`em071_00_0`
  里 20 个 MOD 关节只有 7 个用已解的 `0x06` 布局**，其余在未解类型上。
- **节点→网格空间映射：未成立（2026-11-10 实测）**。按 `matrix[N+i] = diag(S)|anchor−Σchain`
  反解 `p = (anchor − chain − anchor)·128/S`，56 个枢轴只有 **10/56** 落在网格 bbox
  `[0,0,0]..[124.29,45.36,120.12]` 内（x 展开 ±50）。也就是说：骨线叠加**现在画出来会跑到模型外面**，
  映射还没解对（候选：anchor 的处理、S 的口径、chain 是否含根、块空间 vs 节点空间）。
- **A-lite 也不成立（2026-11-10 实测）**：本想用"已证权重的 1,468 顶点 + 已解的 `0x06` 四元数"
  做局部蒙皮，但 `em071_00_0` 第一段 clip（offset 4412、251 帧、loop_frame 0）的
  `decoded_rotation_joints` 是**空集**，`unresolved_joints` 覆盖全部 56 个节点——也就是说这段动作里
  已解的 `0x06` 轨道并没有给出这些关节的旋转。**所以现在没有"能接到蒙皮上的已证旋转数据"。**
- **`0x0E` 已否证为旋转（2026-11-10）**：8 类约定（quat3 四种缩放、f16×3+w 导出、轴角两种、
  Euler 6 序×2 方向×2 单位、逐轴最小二乘）在 5,491 条轨道上全部达不到"帧 0 复现 default quat"，
  最好的 frac<0.05 = 0.034（f16），比"恒等四元数"控制组的 0.040 还差；用 3DS 同怪同 clip 的
  `0x06` 真值做参照（18 对稠密轨道、1,036 帧）同样不成立。**顺带纠正一条口径**：default quat
  不是帧 0 姿态——已证的 `0x06` 上"帧 0 == default"也只命中 6.2%，所以这条判据本身不能用。
  附带事实：`0x06` 轨道 1054/1054 **没有** rest 块，`0x0E` 5491/5491 **都有** rest 块——两者
  很可能是不同通道（例如旋转 vs 平移/相对量），下一步按"`0x0E` 是平移或相对量"重做，而不是再换旋转约定。
- 下一步（顺序改了）：①按"非旋转通道"重解 `0x0E`；
  ②解 144 B 块与节点树的对应，才能带动剩下 57 个 prim；③节点→网格空间映射（10/56 那条）；
  ④以上都成立后，才谈骨骼叠加与整只龙的循环动作。**在那之前不出动画版本，也不画骨线。**

错误码实测字典：`0x805b0003` INVALID_VALUE、`4` INVALID_POINTER、`5` INVALID_ALIGNMENT、
`6` NOT_WITHIN_SCENE、`7` WITHIN_SCENE（scene 泄漏）、`0x17` DRIVER、
`0x805b001f` **未公开**（`INVALID_TEXTURE_DATA_POINTER` 是 `0x19`，不要混用）。

判读：`texture init failed` 不出现 = 格式被收下；`begin scene failed rc=0x805b0007` 成片
= 上一帧 scene 没关；`data=` 是 `0x9…`（CDRAM）还是 `0x8…`（`.rodata`）决定采样能否成立。
Vita3K 不能当纹理裁判：压缩纹理初始化会让模拟器进程直接死，无返回码。

## 8. 待办

1. 装机跑 v72（stamp `diagnostic-v35`），取 `ux0:/data/mhxx/aot.log`；判定见 §7 的三条分支。
2. 出画后按 UBC 口径重出账本（BC1 直通／BC3 直通／超档重编各多少张），再谈 PVRTC4。
3. 若 UBC 仍被挡：先做 PVRTC4 格式探针（内嵌一张离线编码的 256×256），确认接受且采样正确，
   再投入编码器。
4. `tools/mhxx/vram_plan.py` 的默认预算仍是 128 MB／32 MB 预留，须改为 112 MiB／32 MiB。

## v39：骨骼叠加与蒙皮管线实验

这一版在 v38 的场景上叠了**骨线**与**程序驱动的局部蒙皮**，目的只是把"骨架/权重这条链"接到
GXM 上跑通并让画面能看出在动。**它不是原版动作**：LMT 曲线仍未解出，屏幕上的运动由运行时程序
生成（日志、manifest、本文都写 `procedural`）。

**pack 新增的表**（`tools/mhxx/ubc_pack.py`，行号 == mesh0 顶点序号 0..10511，按 blob 顺序）：

| 数组 | 大小 | 含义 |
| --- | --- | --- |
| `scene_pack_skin[10512][8]` | 84,096 B | 4×u8 节点号 + 4×u8 权重；无权重槽全 0 |
| `scene_pack_pivots[56][3]` | 672 B | **拟合**枢轴，raw 网格空间（未乘 `model`） |
| `scene_pack_node_parent[56]` | 56 B | 父节点下标，255 = 根 |
| `scene_pack_skinned_vertices` | — | 1,468（仅用于日志） |

生成时新增的检查（`ubc_pack.py` 默认运行的 self-check 段逐条打印，并写进 manifest 的 `checks` / `skin`）：
skin 行数 == `scene_pack_meshes[0].vertex_count`、权重和恒 255、节点号 < 56、父下标先于子、
枢轴有限且落在 mesh0 raw bbox 内、把生成的头文件**反向解析**回来与 JSON 表逐字节比对。

**两个必须写明的口径**：

1. **权重里的 u8 是 block 下标（0..559），不是节点号**。JSON 的 `indices` 每项都落在该 prim 的
   `blockIds` 组内，最大 559，u8 放不下；packer 用 `blocks[idx].nodeId` 解析成 0..55 的节点号
   再写表。manifest 的 `node_index_rule` 记录这一条。
   JSON 的 `vertex_start` 是 **prim 内**偏移（prim 46/54/59 又从 0 开始），不是 mesh 全局行号；
   packer 用 `prim_base[prim] + k` 得到行号。两处都做了交叉校验。
2. **枢轴是 `fitted`，不是已解**。`-chain*128/S` 只有 10/56 落在 bbox 内，本版改为把 56 个
   `rest_translation_world` 点云按**每轴 min/max → mesh0 raw bbox min/max** 线性映射
   （三轴 scale ≈ 0.08352 / 0.09035 / 0.08885，非严格均匀）。这只是诊断用的对齐：最长的一段
   "骨"因此约 50.6 raw 单位（≈0.33 模型单位，比 0.30 的怪还高一点），骨线会有一部分伸出体表。
   manifest 的 `skin.pivot_fit.kind = "fitted"`，不得读成"节点→网格映射已解"。

**渲染**（`src/platform/vita/gxm_scene.c`）：

- 两块动态 `USER_RW_UNCACHE` + GXM `READ` 内存：`gs_skin`（10,512×24 B）与 `gs_bones`
  （112×24 B 顶点 + u16 索引）。CPU 每帧写，GPU 读。
- 节点姿态：非根节点 `Rz(0.12·sin(1.7t + 0.6·depth))` 绕自身拟合枢轴，`A_i = A_parent · T(p_i)RzT(-p_i)`，
  `t` 每帧 +1/60；根为单位阵。骨线与蒙皮顶点用**同一套** `A_i`。
- 骨线：55 段（56 节点 1 根）`SCE_GXM_PRIMITIVE_LINES`，顶点 pos float4 + uv float2（uv 固定
  (0.5,0.5)），用 mesh0 的纹理与同一对 GXP，tint 3× 提亮。绘制两遍：第一遍 `DEPTH_FUNC_LESS`
  （题面要求的状态），第二遍 `DEPTH_FUNC_ALWAYS` 叠加——骨线在体内，纯 LESS 会被已画的龙身
  全部挡住，第二遍才让"龙身上的骨架线"真的可见。日志 `[gxm-scene] bones: 55 segments, max depth 8,
  two passes (LESS depth-tested, ALWAYS overlay)`。
- 蒙皮：mesh0 改用动态块，逐顶点 `v' = Σ (w/255)·(A_node·v)`；无权重顶点原样拷贝。mesh1（地图）
  仍用包内静态块。
- 日志（每台机器上应逐条出现）：`[gxm-scene] skin: 10512 vertices, 1468 skinned, 56 nodes
  (fitted pivots)`、`[gxm-scene] pivots: fitted by the packer into the raw mesh bbox, not solved`、
  `[gxm-scene] animation: procedural, NOT the asset motion`、每 60 帧的 `frame N ... t=...`。

**这一版什么在动、什么不动**：动的是 1,468 个有权重顶点（其中 1,433 个实际位移 > 1e-4 raw 单位；
35 个只绑在根节点上，故不动）与 55 条骨线；其余 **9,044 个顶点不动**（没有权重），地图不动，
相机只在右摇杆输入时转。离线按同一公式复算：t=1.0 时蒙皮最大位移 23.2 raw 单位（≈0.153 模型
单位），骨段长度恒定（刚体旋转），链无断裂。

**验证包**：`build/vita-vpk/experimental-v76/MHGU-Scene39.vpk`，77,150,426 B，
sha256 `a4d1b4ce7d7e98e1796af22763a3d7e8e9752f6c48744025084bc9aacfb13891`，TITLE 改成
`MHGU Vita Scene Probe39`（同长度替换，TITLE_ID 仍 `MHGU00071`，覆盖安装）。eboot 内 `strings`
可查到 `aot diagnostic-v39 ...` 与 `animation: procedural`；`skin:` 命中 6 处。

**判读**：装上后若日志有 `skin: 10512 vertices, 1468 skinned, 56 nodes` 且屏上龙身局部抽动、
骨架线穿过身体可见 ⇒ 骨线/蒙皮链路（pack→动态块→GXM）成立；若 `skin: tables absent` 或
`bones draw ... rc=` 非 0，则失败在表或绘制状态，按 rc 查。**不要**把这段运动当成原版动作验收。

- **真机反馈（v39 装机）：骨线整体左右镜像**，没有和龙身重合（应当在龙的左右水平位置上倒回来）。
- **v40 按 X 镜像修正**：拟合后 `x' = (mesh_raw_min_x + mesh_raw_max_x) − x`（绕 mesh0 raw bbox 的 X 中心
  翻转，不是直接 `-x`，否则骨线整体平移出包围盒），Y/Z 不变；manifest 记 `skin.pivot_fit.mirror = "x"`、
  `rule = "fitted, x-mirrored per device report"`，日志行 `skin pivots: fitted, x-mirrored per device report`。
  枢轴**仍标 `fitted`**：这次只修了左右的显示方向，节点→网格映射仍未证（10/56 那条依旧成立）。

## v41：整屏方向修正 / 更大场景 / 天空 / XYZ 轴

**真机反馈（v40 装机）**：骨线相对镜头是对的，但**场景（地图）和龙整只倒置**。

### 1. 倒置：只改投影，一条链

根因假设（唯一）：GXM 的窗口变换是 `y_win = 272 + 272·clip_y/w`，而窗口第 0 行是面板**最上面**
那一行，于是 NDC 的 `+y` 落在**屏幕下边**——世界"上"画成了屏幕"下"。这是整屏镜像，不是某只网格的
局部问题，所以修在**所有 3D 内容共用的投影矩阵**上：

```c
proj[5] = -proj[5];   /* 行 1 取反 */        /* gxm_scene.c, 相机构建之后 */
```

日志：`[gxm-scene] projection y-flipped (scene and meshes were upside down on device): proj[5]=-1.1766, one viewproj for meshes, stage and bones`。

同时把"骨线与网格同一 `viewproj`"做成结构事实，而不是注释：两侧都只调
`gs_mvp(out, viewproj, model)`（`gs_mat_mul` 的唯一 3D 调用点），网格用各自 `model`、骨线用
`meshes[0].model`，投影（含这次的 `proj[5]`）完全共用。第一帧骨线绘制时打印实际上传的矩阵：

`[gxm-scene] bones share the mesh viewproj: one proj*view*model0 for both (mvp[5]=-0.0078, mvp[15]=...)`

**没有**用"翻转模型矩阵"这种局部办法：模型侧翻转只会动一只网格，地图和骨线会各自跑偏。

### 2. 更大的场景（packer 选片）

`tools/mhxx/ubc_pack.py` 不再硬编码 `stage/m17d/a01.arc`，改为读资产清单
`build/mhgu-assets/store-v1/members.tsv`：只统计 `kind = mod` 且路径正好是
`<arc>/stage/<id>/<chunk>.arc` 的成员，按"单 MOD 字节数"降序，取**单 MOD ≤ 3 MiB** 的最重一个，
再用**整包 ≤ 8 MiB** 兜底（超了试下一个，全部超了报错退出）——本次 299 个候选里第一个就通过：

| 项 | v39/v40 | v41 |
|---|---|---|
| stage arc | `stage/m17d/a01.arc` | **`stage/m24d/a01.arc`** |
| MOD 成员 | `m17a01d`（1,124,868 B） | **`m24a01d`（1,608,224 B，67 prim）** |
| 顶点 / 三角形 | 40,930 / 34,224 | **56,395 / 70,641** |
| 地面贴图 | `m17a01d-jimen_BM` 1024² BC1 | **`m24a01d-jimen03_BM` 1024² BC1** |
| 天空贴图 | — | **`m24a01d-kiri00_BM` 128² BC3** |
| pack.bin | 2,093,056 B | **2,699,264 B**（≤ 8 MiB） |

地面仍取名字含 `jimen` 的贴图（BC1/BC3 均可），没有就退到最大 BC1/BC3。manifest 新增
`stage_selection`（规则、候选清单、被拒原因、选中行的顶点/三角形/字节）与
`textures[].role = monster | stage-ground | stage-sky`。

### 3. 天空

同一 stage arc 里挑名字含 `enkei`/`kumo`/`sora`/`kiri` 的 BC1/BC3 贴图，取**尺寸最大者**（本次
`kiri00_BM` 128×128 BC3，是 `m24d/a01` 里唯一能按 TEX 头解析通过的最大"天空名"贴图；`kumo01/03`、
`enkei03/04` 的头里 level-1 偏移与 128²×1.0 B/px 不符，解析器按既有规则拒绝，不当作候选）。
它作为 **pack 的最后一个纹理**（`textures[2]`；`gxm_scene.h` 的 `GXM_SCENE_MIN_TEXTURES_FOR_SKY`
记下这条约定，2 纹理的 v39/v40 包照常加载、只是没有天空）：

- 全屏四边面（clip 空间 ±1，uv 0..1），mvp 传单位阵，**在所有 3D 内容之前**绘制；
- 深度写入关、深度测试关（GXM 没有独立的"关测试"开关，用 `DEPTH_FUNC_ALWAYS` 即该状态），
  画完把状态恢复成网格要的 `LESS` + 写使能；
- 与其它纹理一样走 `sceGxmTextureInitLinear`（失败再 `sceGxmTextureInitSwizzled`），rc 逐条进日志：
  `tex2 init linear rc=0x0`，以及 `[gxm-scene] sky: tex2 of 3 (128x128) on the full-panel quad, drawn first with depth test and write off`。

### 4. 右上角 XYZ 轴示意

同一对 GXP（`in_pos` float4 + `in_uv` float2，mvp + tint）、`SCE_GXM_PRIMITIVE_LINES`，三条各画
一次：X 红 (1,0,0,1)、Y 绿 (0,1,0,1)、Z 蓝 (0,0,1,1)。顶点是世界空间的三条单位轴（原点→+X/+Y/+Z），
每帧的矩阵只用**相机的 view 旋转**（view 的第 0/1 行）、不用平移，正交缩放后平移到固定像素框
`x∈[880,940]`、`y∈[12,72]`（面板左上为原点，向下为 +y），与场景相机位置无关，只随 yaw/pitch 转。
矩阵的 y 项带 `ysign`（本次 = −1），与 `proj[5]` 同号，保证"世界向上"在屏幕上仍朝上。

tint 是**乘**在采样值上的，为了让颜色就是 tint（而不是 tint × 某个贴图texel），额外上传了一张
8×8 全白 BC1 小贴图（`gs_white_tex`，32 B，放在同一块 overlay 内存里），uv 固定 (0.5,0.5)；
全白字节在 linear/swizzled 两种布局下都读作白色，回退路径不会变色。

日志：初始化一次 `[gxm-scene] axis gizmo: box x=[880,940] y=[12,72] px (fixed panel corner), view rotation only, ortho, 3 lines, tints red/green/blue`，
之后每 60 帧 `[gxm-scene] axis gizmo: lines=3 yaw=0.00 pitch=0.35`。

### 5. 这一版的画面预期

龙正立站在 m24d 的地面上，天空（`kiri00`）铺满整屏在场景之后（z 上最远、不写深度），右上角小
三轴随右摇杆的 yaw/pitch 一起转；骨线仍与龙身重合（与网格共用同一个 `viewproj`）。

## v42：四个症状各自落到一条可验证的诊断

**真机反馈（v41 装机）**：①骨线要绕 **X 轴 180°** 才与龙身重合；②看不到"更大的场景"，只有一个
拱形模型（龙站在上面）；③UV 贴图不匹配；④天空是错乱的马赛克色块。

四个症状**分别**改在一处，且各有一条日志行（`ux0:/data/mhxx/aot.log`），不靠"改一处宣称全修"：

| 症状 | 改/诊断在哪 | 日志行（真机读数就在这一行里） |
| --- | --- | --- |
| ① 骨线 X-180 | `gxm_scene.c` 骨线 mvp | `[gxm-scene] bones rotated 180 about X (device report: bones need x-180 to match the mesh)` |
| ② 只有一段拱形 | `ubc_pack.py` 合整 arc 的**全部** MOD | `[gxm-scene] stage: %u mods merged, %u verts, %u tris` ＋ 每个 MOD 一条 `stage segments: ...` |
| ③ UV 不匹配 | `ubc_pack.py` 先统计 derived 占比再二选一 | `[gxm-scene] stage uv: derived %u/%u prims`（+ `stage uv: world-planar, tiles=%u`） |
| ④ 天空马赛克 | `gxm_scene.c` 天空三项自检 | `[gxm-scene] sky: %ux%u %s bytes=%u (expect %u)`（+ 对齐/UV/CLAMP 一条） |

### 1. 骨线绕 X 180°（明确指令）

骨线顶点块里存的是**原始 mesh 空间**的枢轴与骨段端点，GPU 端乘 `model0`。所以 180° 绕 X 放在
**乘 model 之后**：`mvp_bones = proj · view · Rx180 · model0`，即对变换后的点做 `(x, −y, −z)`
（`Rx180 = diag(1, −1, −1, 1)`，`gxm_scene.c` 的 `gs_rx180`）。骨段两端走同一矩阵，枢轴与端点一起
转，骨架不会断开。

**网格一个字节没动**：`meshes[i].model` 照旧，只有骨线那一次 draw 的 mvp 插入了 Rx180。日志：

```
[gxm-scene] bones rotated 180 about X (device report: bones need x-180 to match the mesh)
[gxm-scene] bones mvp = proj*view*Rx180*model0, mesh0 mvp = proj*view*model0 (mvp[5]=..., mvp[15]=...)
```

（v41 那条 `bones share the mesh viewproj` 的记录因此换成上面第二条：两者仍然共用
`proj·view`，差别只有骨线那一个 Rx180，写清楚而不是留一句已经不成立的"完全相同"。）

### 2. "只看到一个拱形模型" = 只画了一个 chunk 的一段，不是场景没换

v41 只打包 `stage/m24d/a01.arc` 里**单个最大 MOD**。MHGU 的地形是**按 chunk 分多个 MOD** 拼的，单个
MOD 只是一段墙／桥／拱。v42 把该 arc 里**所有 MOD member** 全部并入 stage：

| MOD member | 字节 | 顶点 | 三角形 |
| --- | --- | --- | --- |
| `m24a01d` | 1,608,224 | 56,395 | 70,641 |
| `m24a01d-a00` | 700,420 | 25,348 | 25,917 |
| `m24a01d-c00` | 19,308 | 689 | 664 |
| `m24a01d-c01` | 6,396 | 206 | 157 |
| `m24a01d-sky` | 2,236 | 64 | 71 |
| **合计 5 个** | — | **82,702** | **97,450** |

- 每个 MOD 一个 `GxmSceneMesh`（`meshes[1..]`），`vertex_offset`/`index_offset` 依次排在同一个
  `pack.bin` 里。**不能焊成一个 mesh**：82,702 顶点超 u16 索引上限（65,535），而这条渲染路径用的是
  `SCE_GXM_INDEX_FORMAT_U16`。manifest 记 `merge.one_mesh_per_mod_reason`。
- **一个共享 model 矩阵**（`stage_shared_model`，取自并集 bbox：scale = 2.0 / 936,856）给所有 stage
  mesh，不是每块各自归一化——否则每块的中心都会被搬到原点、全叠在一起。合并后 stage 几何
  2,569,548 B（上限 **12 MiB**）。
- 超限时按**体积最大者优先**截断（`pick_mod_members` 已按 member 字节降序，所以丢的是最小的），
  记 `truncated %u mods`，manifest 里每个被丢的成员带原因。
- **未解、必须写清**：整块地形还需要**每个 chunk 的放置矩阵**（placement matrix），本项目**没有解出**
  这一层。本版只是把同一 arc 的多段按各自**原始坐标**并排放在一起（共享一个 model 矩阵）。

日志（真机）：

```
[gxm-scene] stage: 5 mods merged, 82702 verts, 97450 tris
[gxm-scene] stage segments: mod0 centre=0.000 0.000 0.000 extent=2.000 0.997 1.906 verts=56395 tris=70641
[gxm-scene] stage segments: mod1 centre=-0.005 -0.172 -0.052 extent=0.050 0.037 0.043 verts=25348 tris=25917
[gxm-scene] stage segments: mod4 centre=-0.013 -0.171 -0.050 extent=0.025 0.012 0.010 verts=64 tris=71
...（每个 MOD 一条，带 bbox 中心与尺寸，模型空间 = 实际绘制空间）
```

段中心/尺寸是在**设备端**从顶点量出来的（`gs_mesh_bounds`），不是把 packer 的数字原样转发，
所以它证实的是"这些块确实分开摆着"。注意 mod1..mod4 在模型空间里只有 0.05 量级——它们本来就
比主块小两个数量级，共享一个 model 矩阵才会这样；这正是"按原始坐标摆放"的可验证后果。

### 3. UV 不匹配：先证明，再改，只改一处

packer 对 stage 的**每个 prim**记录 UV 选择（`s16`/`u16`/`f32`/`derived` 与分数），statistics 打进
header（`scene_pack_stage_uv_*`），设备端打一行：

```
[gxm-scene] stage uv: derived 12/74 prims
```

实测 **derived 12 / 74 = 16.2% ≤ 30%**，所以走"≤ 30%"这一支，**只改一处**：地面贴图 UV 改成按
该 MOD 的 bbox 世界尺寸平铺（`tiles = 1`）：

```
u = (x − min_x) / size_x * tiles      v = (z − min_z) / size_z * tiles      tiles = 1
```

`v` 取 z 是因为地面是水平面（俯视平铺）。日志第二行：

```
[gxm-scene] stage uv: world-planar, tiles=1
```

**没有**两个都上：若 derived 占比 > 30%，packer 保留原 UV、`tiles = 0`，设备端改打
`stage uv: asset/derived kept (...)`，文档里就该写"派生 UV 是贴图对不上的主因"。本版不是那种情况，
manifest 的 `stage_selection.uv` 一并记了 `readings {u16: 61, s16: 1, derived: 12}`、阈值与结论。

### 4. 天空马赛克：三项都查了，全部相符 → 记 unknown，不再猜

`kiri00_BM` 是 **128×128 BC3**。三项自检（设备端，逐项数值）：

| 检查 | 实测 | 结论 |
| --- | --- | --- |
| 格式码没被当成 UBC1 | `format = 0`（BC3，1.0 B/px）→ `UBC3_1BGR` | 相符 |
| 长度 = 宽×高×bpp | `bytes=16384`，`expect 128*128*1 = 16384` | 相符 |
| 数据 4096 对齐 | pack 内 `data_offset = 0x351000`（3,477,504，4096×849） | 相符 |
| 全屏 quad UV / sampler | clip ±1 配 uv 0..1，`sceGxmTextureSet{U,V}AddrMode = CLAMP`，mips=1 | 相符 |

日志：

```
[gxm-scene] sky: 128x128 UBC3 bytes=16384 (expect 16384)
[gxm-scene] sky: offset 0x351000 aligned4096=1 quad uv 0..1 clamp sampler mips=1 bytes match width*height*bpp
```

三项全相符而画面仍是马赛克，按既定规则**不再猜**：

> **sky texture is likely a cloud/kiri mask, not a colour image: unknown**

即 `kiri`（霧）这张图很可能只是雾/云的**蒙版**（BC3，带 alpha），本身不是彩色天空图；把它拉满全屏
本来就会是一片错色块。旁证（**只记录，本版不改**，改选就是继续猜）：`kiri` 是 `SKY_NAME_KEYS` 里
的雾/云关键词，而真正的彩色天空图 `m24a01d-sky03..sky06_BM`（1024² BC3，各 1,048,576 B level-0）
名字里含 `sky`——这个词**不在**关键词表里，所以它们进了 `others` 池、没被选中。下一版若要换，
只需把 `sky` 加进 `SKY_NAME_KEYS` 并重跑 packer；本版按"先证后改、不猜"的规则不动它。

### 5. 本版 pack 与构建

| 项 | v41 | v42 |
|---|---|---|
| stage mesh 数 | 1 | **6（1 怪物 + 5 MOD）** |
| stage 顶点/三角形 | 56,395 / 70,641 | **82,702 / 97,450** |
| stage UV 规则 | 逐 prim（asset/derived） | **world-planar, tiles=1** |
| 骨线 | `proj·view·model0` | **`proj·view·Rx180·model0`** |
| pack.bin | 2,699,264 B | **3,493,888 B**（≤ 12 MiB） |
| 天空 | `kiri00_BM` 128² BC3 | 同（三项自检全相符，记 unknown） |

## v44：MRL 材质→贴图绑定解出来了（本轮唯一目标）

v39..v43 一直写着"MHGU 一个材质配一张图，绑定没解出来，所以整块地形只用一张图"。**这个说法本轮作废**：
绑定在 MRL 里，只是字段不在记录头而在材质的参数块里。

### 1. MRL 结构（`stage/m24d/a01.arc` 五对 MOD/MRL 全部按此解析）

每个 stage chunk 的 MOD 和 MRL 是**同一 member 路径**的两个 member（`...-sky`、`...-a00`、`...-c00`、
`...-c01`、`...m24a01d`）。MRL 头：

```
+0x00 'MRL\0'
+0x04 u32 count_a            （所有样本都是 34）
+0x08 u32 材质记录数          （= 该 chunk 的 MOD 材质数，Scene_Material 除外）
+0x0C u32 贴图数
+0x14 u32 section1 偏移       （恒 0x1C）
+0x18 u32 section2 偏移       （= 0x1C + 贴图数*76，逐次校验相等）
section 1: 贴图数 × 76 B = u32 类型hash(0x241f5deb=TEX) + u32 + u32 + char[64] member 路径
section 2: 材质记录（60 B）+ 每条的参数块（608 或 800 B）
```

材质记录 `+0x04` 是**材质名的哈希**：反射 CRC-32（多项式 0xEDB88320，初值 0xFFFFFFFF），
**不做最后异或**。`zlib.crc32(x) == name_hash(x) ^ 0xFFFFFFFF`。50/50 条记录都靠它反查到 MOD
材质名，所以"第 i 条记录属于哪个材质"是**校验出来的恒等式**，不是顺序假设。

### 2. 绑定字段：参数块 `+0x58` / `+0x7C`，1 基贴图索引

| 参数块长度 | 字段偏移 | 含义 |
| --- | --- | --- |
| 608 B (`0x260`) | **+0x58** | 1 基贴图索引（`-1` 得 MRL 贴图表下标） |
| 800 B (`0x320`) | **+0x7C** | 同上（800 B 变体在前面多一个参数项，所以偏移会移动） |

`stage/m24d/a01.arc` 主 chunk 自检：27 个 608 B 块给出 1..7 与 18..36，16 个 800 B 块给出 8..17 与
25..27，**并集恰好 1..36，正好覆盖 MRL 列出的 36 张贴图**，无越界、无遗漏。
`stage/m17d/a01.arc` 独立复现：14 张贴图，608 块给 1..6/12..14，800 块给 5..11，并集 14/14。

`tools/mhxx/mrl_bind.py --report` 会打印贴图表、材质名 `m00_<k>` 后缀表（后缀最大 28，**不是**贴图
索引）、每条记录的哈希匹配、逐材质 `-> texture N <名字>`，以及 `bound: True/False`。

### 3. pack 的变化（v44）

| 项 | v43 | v44 |
|---|---|---|
| stage mesh | 5（每 MOD 一个） | **12（每 MOD×贴图组一个）** |
| 贴图 | 2（怪物 + 地面单张） | **8（怪物 + 7 张 MRL 贴图，含 4 张天空/雾）** |
| 每 prim 的贴图 | 全部同一张 | **按材质绑定的那张**（`texture_bindings` 表） |
| 天空 | CPU 8×64 渐变满屏 quad | **原版 sky/kiri/enkei 贴图 + 原版 prim（53 个）** |
| pack.bin | 3,477,504 B | **4,558,848 B**（≤ 12 MiB） |
| 骨线枢轴 | 权重顶点质心 | 同（56/56 在 mesh raw bbox 内） |

保留 `model-planar` UV（tiles=8）：UV 解码规则没变，本轮只换贴图绑定。贴图预算：每张贴图取被 prim
引用次数（天空图优先，因为只有 8–24 KB 且天空几何要用），超出 8 个渲染槽或 6 MiB 时按引用次数截断，
被截断的记进 `stage_texture_plan.dropped`，并回退到引用最多的那张——**不静默替换**。

manifest 新增 `texture_bindings: [{texture_index, name, member, role, prims, tris, meshes}]` 与
`mrl_binding`（mrl_bind 的完整报告），自检新增
`every_prim_has_a_texture_index` / `textures_referenced_equal_textures_emitted` /
`mrl_binding_decoded` / `sky_uses_original_geometry`。

设备端日志：

```
[gxm-scene] texture_bindings: 8 textures, 12 meshes, 2 sky mesh(es) via texture 1 (53 prims); every mesh samples pack->meshes[i].texture_index
[gxm-scene] sky: original geometry via texture 1 (53 prims)
```

## 九、原版材质绑定解出（v43，2026-11-11）

**这是所有"贴图不匹配"的真正根因**：MOD 里 43 条材质记录只有 64 字节名字（`XfBAW_1__m00_3`），
其余全 0，**不含贴图引用**；绑定在 **MRL** 里。

- MRL 头：`MRL\0`、`+04` 绑定记录数、`+08` = MOD 材质数、`+0C` = 贴图数；`+0x28` 起贴图名，
  每条 **76 字节**（`stage\m17d\m17a01d\m17a01d-jimen_BM` 这种），**顺序即贴图索引**。
- 每张材质记录 `+0x04` = **crc32(材质名) 去掉最后异或**，50/50 条都能解析回 MOD 材质。
- 贴图索引是参数块里的 **1 字节、1-based**：608 字节块在 `+0x58`、800 字节块在 `+0x7C`，取值减一。
- 交叉验证：`stage/m24d/a01.arc` **36/36 张全覆盖无空洞**、`stage/m17d/a01.arc` 14/14。
- 被否掉的假设：材质名后缀 `m00_<k>` **不是**贴图索引（最大 28 > 14）。

工具：`tools/mhxx/mrl_bind.py --report`（绑定表 + 否证扫描）。pack 现在按真实贴图拆 mesh，
`stage/m24d/a01.arc` 出 **12 mesh / 8 贴图**，其中 `kiri01_BM`（53 prim／74,475 三角形）、
`enkei01_BM`、`enkei02_BM`、`kiri00_BM` 是**原版天空/远景几何**，不再用程序渐变。

### v43 产物

| 项 | 值 |
| --- | --- |
| 归档／ELF | `switch-1.4-v108`（414 对象）／`production-native-v108`，link rc 0 |
| VPK | `build/vita-vpk/experimental-v83/MHGU-Scene43.vpk`，79,074,217 B，sha256 `8847d658…`（与 v82 **逐字节相同**） |
| 闸门 | `aot diagnostic-v43` ×1、`pivots from weighted vertices` ×2、`texture_bindings` ×1、`sky:` ×4 |
| 骨线 | 枢轴改用**权重顶点质心**（24 直接 + 32 祖先），自检 `pivots inside mesh raw bbox: 56/56`；`Rx180` 已删除 |

仍未解：多 chunk 之间的**放置矩阵**（本版是各 MOD 原始坐标并排）、`0x0E` 轨道语义、
144 B 块与节点树的绑定。

## v45（stamp `aot diagnostic-v44`）：四张设备报告，四个根因

本版只回答 v43/v44 报告的四件事（天空没了 / 骨线扭曲 / 地面偏蓝 / Z 轴蓝线缺失），每件都落到
一条可复算的检查或一条日志，没有一处"调一下看看"。

### 1. 天空没了：v44 的 8 个渲染槽把 `sky02..sky09` 全截掉了

`python3 tools/mhxx/mrl_bind.py --report` 在 `stage/m24d/a01.arc`（5 对 MOD/MRL）上给出主 chunk
的 MRL 贴图表 **36 张**，其中按名字是天空的是 `sky02/03/04/05/06/07/09`（该 arc 里**没有**
`sky08`）。v44 只发 8 张，被截断的 36 张全部回退到 `kept[0]`，而 `kept[0]` 是 `m24a01d-kiri01_BM`
（雾/云遮罩）——所以天空几何采样的是雾遮罩，真正的 sky 贴图**一张都没进包**。

v45 的 packer 改动（`tools/mhxx/ubc_pack.py`）：

| 项 | v44 | v45 |
|---|---|---|
| stage 贴图槽上限 | 7（+怪物 = 8） | **15（+怪物 = 16 = `GXM_SCENE_TEXTURE_COUNT`）** |
| 排序键 | 被 prim 引用**次数** | **被引用三角形数**（先 `sky*`，再按三角形数） |
| 同一 member 多个 MRL 索引 | 各占一个槽 | **只占一个槽**（`ki00` 在 v44 占了 2 个） |
| 预算 | 贴图单独 6 MiB | **整个 pack 12 MiB**（先扣几何与怪物贴图） |
| 截断 | 静默回退 | 日志 `textures truncated: N` + manifest `texture_plan.dropped` |
| 回退目标 | 全局 `kept[0]`（雾遮罩） | **同类里被引用最多的那张**（sky* / 其他），不跨类 |

结果（`build/vita-ubc-scene/pack-v1/manifest.json`，pack.bin **11,890,688 B** ≤ 12 MiB，
20 个 mesh，`textures truncated: 26`）：

| 槽 | sheet | 格式 | 尺寸 | B | 被引用三角形 |
|---|---|---|---|---|---|
| 0 | `em071_02_BM` | BC3 | 256x256 | 65,536 | 怪物 |
| 1 | `m24a01d-sky09_BM` | BC3 | 128x128 | 16,384 | 184 |
| 2 | `m24a01d-sky05_BM` | BC3 | 1024x1024 | 1,048,576 | 114 |
| 3 | `m24a01d-sky04_BM` | BC3 | 1024x1024 | 1,048,576 | 95 |
| 4 | `m24a01d-sky06_BM` | BC3 | 1024x1024 | 1,048,576 | 95 |
| 5 | `m24a01d-sky03_BM` | BC3 | 1024x1024 | 1,048,576 | 76 |
| 6 | `m24a01d-sky02_BM` | BC1 | 128x128 | 8,192 | 32 |
| 7 | `m24a01d-ki00_BM` | BC1 | 1024x1024 | 524,288 | 22,591 |
| 8 | `m24a01d-iwa00_BM` | BC1 | 1024x1024 | 524,288 | 17,211 |
| 9 | `m24a01d-iseki07_BM` | BC1 | 1024x1024 | 524,288 | 2,930 |
| 10 | `m24a01d-iwa01_BM` | BC1 | 1024x1024 | 524,288 | 2,394 |
| 11 | `m24a01d-koke00_BM` | BC1 | 1024x1024 | 524,288 | 2,171 |
| 12 | `m24a01d-jimen02_BM` | BC1 | 1024x1024 | 524,288 | 2,013 |
| 13 | `m24a01d-mud03_BM` | BC1 | 1024x1024 | 524,288 | 2,001 |
| 14 | `m24a01d-mud01_BM` | BC1 | 1024x1024 | 524,288 | 1,471 |
| 15 | `m24a01d-gake01_BM` | BC1 | 1024x1024 | 524,288 | 955 |

**sky02..sky09 进来了 6 张**（02/03/04/05/06/09）。`sky07` 没进包，原因不是槽位，而是它的 TEX
头自相矛盾（见第 3 节：11 张 member 声明 0x17/BC3，但 mip 表与 0.5 B/px 的布局一致）。设备端
每张都打一行：`[gxm-scene] tex%u %s %ux%u %s bytes=%u`。

因为"每个 (MOD, 贴图) 组一个 mesh"，组的数量从 12 涨到 19，`STAGE_MOD_COUNT_MAX` 从 16 提到
**23**（渲染端 `GS_MAX_MESHES` 是 24，含怪物）。

### 2. 骨线严重扭曲：层级累乘用了世界空间枢轴

v44 的 `gs_skin_pose()` 是 `pose_i = pose_parent × Rz(绕 pivot_i)`，而 `pivot_i` 是**世界/raw
空间**质心。子节点枢轴里已经含了父节点那一段偏移，每层再乘一次就等于把偏移**逐层重复加**——旋转
叠加、平移翻倍，看上去就是骨线飞出去。

v45 改成标准**父相对枢轴**（日志点名：`[gxm-scene] skin pose: parent-relative pivots`）：

```
p_local_i = pivot_i − pivot_parent                  （同一 raw 空间，单位一致）
pose_i    = pose_parent × T(p_local_i) × Rz(a_i) × T(−p_local_i)
```

枢轴表本身没动（packer 依旧发 raw 空间质心）。角度改成 **t=0 恰好为 0 的增量形式**
`0.12·(sin(1.7t+phase) − sin(phase))`，于是 t=0 必须是"什么都没发生"。这不是注释里的承诺，而是
设备上跑的硬自检 `[gxm-scene] skin self-check t=0:`：

1. 全部 56 个 pose **逐元素等于单位矩阵**；
2. 10512 个蒙皮顶点与 pack 里原始顶点**逐位相同**（`gs_bits_same()` 比 32 位原始位，不是 `==`，
   所以 `-0.0/+0.0` 和一 ulp 都算不同）。

蒙皮公式同时改成**残差形式** `dst = v + Σ wᵢ·(Mᵢv − v)`，并在残差恰为 0 时直接回写源顶点。原因很
具体：权重之和是 255（packer 已验），但 `255/255` 之和不保证在二进制里恰好是 1.0f，v44 的
`Σ (wᵢ/255)·v` 会给**静姿态**引入一 ulp 的静态畸变——那正好会被第 2 条自检抓到。

### 3. 地面偏蓝：先把格式/字节证自洽，再谈颜色

三层，都是"不符就报错/跳过并说明"，没有一层静默：

1. **packer**（`texture_self_check()`，每张进包贴图）：`format_id` 必须是 0x17/0x13 且与记录的
   BC 类型、bpp 一致；`byte_count == (w/4)·(h/4)·block_bytes`（BC3 16 B/块 = 1.0 B/px、BC1 8 B/块
   = 0.5 B/px，**整数**算，不用浮点）；`level0` 切片长度 == byte_count；`header_data_size >=
   byte_count`；`data_offset % 4096 == 0`；`data_offset + byte_count <= blob`。任何一条不符
   → `PackError` → **退出码 90**，不写文件。16/16 全过（结果同时写进 manifest 的
   `textures[*].self_check`）。
2. **渲染端**：`mesh.texture_index < pack->texture_count` 且 `< GXM_SCENE_TEXTURE_COUNT`，否则
   **跳过该 mesh** 并打 `[gxm-scene] mesh%u tex=%u is outside the pack ...`；每个 mesh 第一次画
   时打 `[gxm-scene] mesh%u tex=%u (%s)`。
3. **根因（已定位，不是配色问题）**：v44 把所有被截断的贴图回退到 `kept[0]`，而 `kept[0]` 是
   `kiri01`（雾遮罩），**整片地形（53 prim／74,475 三角形）都在采样一张雾贴图**，这就是"地面变
   蓝"。v45 换上 `jimen02 / mud01 / mud03 / gake01 / ki00 / iwa00 / iwa01` 等地形/岩石贴图，并
   把回退改成"同类里被引用最多的那张"，地形不再跨类落到雾遮罩上。

仍然**没解**的一张：`m24a01d-iseki05_BM`（被引用 **33,794 三角形**，本 arc 里最大的地形贴图）。
它与另外 10 张 member 一样，头里写 `0x17`（BC3，1.0 B/px）但 mip 表的 level-1 偏移与 0.5 B/px
的布局吻合，例如 `iseki05`：成员 352,320 B、payload 352,256 B、`word[6]`=262,144 = 一张 512²
BC3 的 level-0，但头里的层级数 11 推出 1024²，两者不可能同时成立。**判定为头不自洽 → 拒绝进包**，
不按"大概是 512² BC3"去猜。被拒的 11 张：`kusa01 / iseki05 / iseki08 / sky07 / kumo01 / kumo03 /
enkei03 / enkei04 / rock03 / wall03 / tuta00`。

> `ground colour cast unresolved`
>
> 本版的 16 张全部**证过**格式/字节/偏移自洽，被拒的 11 张也点名了；在这个前提下如果设备上地面
> **仍然**偏蓝，那就不是格式/字节问题，而是材质→贴图绑定或 UV 的问题。本版**不调任何颜色**：
> 下一步应当是解出上面 11 张 member 的头（首选 `iseki05`，三角形最多），以及核 `model-planar`
> UV（tiles=8）与真实 UV 的差异。

### 4. Z 轴蓝线缺失 + 半透明黑底

overlay 块的区间（设备端打 `[gxm-scene] overlay layout:`，重叠判定是算出来的，不是写在注释里）：

| 区间 | 字节 | 用途 |
|---|---|---|
| `GS_OVL_SKY_VERT` | 0..144 | 满屏天空 quad（6 顶点） |
| `GS_OVL_SKY_INDEX` | 144..156 | 天空 quad 的 u16 索引 |
| `GS_OVL_GIZMO_VERT` | 192..336 | 三轴各 2 顶点 |
| `GS_OVL_GIZMO_INDEX` | 336..348 | 三轴各 2 个 u16 |
| `GS_OVL_GIZMO_BG_VERT` | 384..480 | **v45 新增** 黑底 quad（4 顶点） |
| `GS_OVL_GIZMO_BG_INDEX` | 480..492 | 黑底 quad 的 6 个 u16 |
| `GS_OVL_WHITE_TEX` | 4096..4128 | 8x8 白 BC1 tint tile |
| `GS_OVL_SKY_GRAD` | 8192..10240 | 8x64 天空渐变（v43 兜底） |

区间两两不相交（块 12,288 B 装得下），所以 v44 的 Z 轴缺失**不是**布局覆盖，而是**索引值**：
每条轴都是一条独立的 2 顶点流（`GS_OVL_GIZMO_VERT + axis*2*24`），流内索引只能是 0/1；v44 写的
是绝对顶点号 0..5，于是第三条（Z/蓝）用索引 4、5 去读该流的 384/408 字节处——那是 gizmo 顶点区
之后、白 tile 之前的**未初始化内存**，两个顶点重合 → 退化线段 → 蓝线消失（而 Y 轴顺手把 Z 的
线画成绿色）。v45 写 `i & 1`，并打 `[gxm-scene] gizmo drew %u lines`（应为 3）。

黑底：在三条线**之前**画一个覆盖 gizmo 盒（`x=[880,940] y=[12,72]` px，clip 空间、mvp 取单位阵）
的四边形，颜色纯黑、`alpha = 0.55`。GXM 的混合状态只挂在 fragment program 上，所以**另建一个带
`SceGxmBlendInfo` 的 fragment program**（同一个 GXP 再 patch 一次）：
`colorSrc=SRC_ALPHA`、`colorDst=ONE_MINUS_SRC_ALPHA`、`colorFunc=ADD`，alpha 同理，
`colorMask=ALL`。画完 `sceGxmSetFragmentProgram(s_ctx, s_fp)` 切回原 program，再看三条线。深度
`ALWAYS`、前后都不写深度。日志 `[gxm-scene] gizmo bg: alpha=%.2f blend program rc=0x%x`；建程序
失败只损失黑底，不损失三条线（那条日志明说）。

### 5. v45 产物

| 项 | 值 |
| --- | --- |
| 归档／ELF | `switch-1.4-v109`（414 对象）／`production-native-v109`，link rc 0 |
| pack.bin | 11,890,688 B（v44：4,558,848 B），20 mesh / 16 贴图，`textures truncated: 26` |
| VPK | `build/vita-vpk/experimental-v84/MHGU-Scene44.vpk`，83,424,847 B，sha256 `0a451672…` |
| 闸门 | `aot diagnostic-v44`、`skin pose:`、`gizmo bg:`、`overlay layout:` |

### 6. 仍未解（按优先级）

1. `ground colour cast unresolved`（见第 3 节）：11 张头不自洽的 member，先解 `iseki05`。
2. `sky07` 正是这 11 张之一，所以天空里少一张真实 sky 贴图。
3. 多 chunk 之间的**放置矩阵**（本版仍是各 MOD 原始坐标并排）、`0x0E` 轨道语义、144 B 块与节点
   树的绑定。

### v44：天空/骨线/地面/坐标轴四个真机问题

| 问题 | 根因 | 修法 |
| --- | --- | --- |
| 天空贴图没了 | 贴图槽上限 8，真正的 `sky02..sky09` 被截掉，留下的全是 64²/128² 的 `kiri`/`enkei` 雾遮罩 | 槽位 8→**16**（packer 与渲染端 `textures[16]` 同步）；按"被引用三角形数"排序保留；`sky02/03/04/05/06/09` 进场（`sky07` 的 TEX 头自相矛盾被拒，点名记录） |
| 骨线严重扭曲 | 层级累乘把**世界空间**枢轴当局部旋转中心：`pose_i = pose_parent × Rz(绕 pivot_i)` → 旋转叠加、平移翻倍 | 改**父相对枢轴** `p_local = pivot_i − pivot_parent`，逐位复算自检：`pose=identity 56/56`、`t=0` 蒙皮顶点与原始 **10512/10512 逐位相同（worst delta 0）**；顺带把蒙皮改成残差式 `v + Σw(Mv−v)`，消除 255 权重非二进制精确带来的 1 ulp 静态畸变 |
| 地面贴图变蓝 | v44 把 36 张被截断贴图**全部回退到 `kiri01`（雾遮罩）**，整片地形 53 prim／74,475 三角形都在采样雾图 | 按同类回退；`texture_self_check()` 逐张验 `format↔BC/bpp`、`byte_count == (w/4)(h/4)·block`、`offset%4096`、blob 边界，不符直接 `PackError` 退出；11 张头不自洽的 member 点名保留在文档（含最大的 `iseki05` 33,794 tri），地面偏色标 `unresolved`，不猜着调色 |
| XYZ 轴缺蓝 Z 线 | **索引值 bug**，不是布局覆盖：每条轴是独立 2 顶点流，v44 写了绝对顶点号 0..5，Z 读索引 4/5 → 读到未初始化区（384/408）→ 退化线段 | 索引改 `i & 1`；overlay 布局实测两两不相交：`sky=0..156 gizmo=192..348 tile=4096..4128`（bg quad 384..492、gradient 8192..10240、block 12288） |
| 轴要半透明黑底 | 原 fragment program 是 `blend=NULL` 建的，改 tint 不会半透明 | 同 GXP 再 patch 一个带 `SceGxmBlendInfo`（SRC_ALPHA／ONE_MINUS_SRC_ALPHA／ADD）的 fragment program，`alpha=0.55`、depth ALWAYS、不写深度，画完切回 |

产物：`build/vita-vpk/experimental-v84/MHGU-Scene44.vpk`，83,424,847 B，sha256 `0a451672…`，
stamp `aot diagnostic-v44`；pack 4,558,848 → **11,890,688 B**（16 贴图／20 mesh，`textures truncated: 26`）。

---

## 十、TEX 头其实写着宽高（v46，2026-11-11）

v43/v44 三轮"贴图不对"的真正根因在打包器自己的 TEX 解析，不在 GXM，也不在绑定。
用 `stage/m24d/a01.arc` + `enemy/em071_00.arc` 实测出的容器布局：

| 偏移 | 含义 |
| --- | --- |
| `+0x00` | `TEX\0` |
| `+0x08` u32 | bit0..4 = **mip 数 N = log2(max(w,h))+1**；**一个置位在 `6+log2(w)`** → 宽；**一个置位在 `19+log2(h)`** → 高 |
| `+0x0C` | bit8..15 = 格式（`0x17`=BC3 1.0 B/px、`0x13`=BC1 0.5 B/px） |
| `+0x10` u32 | 像素载荷字节数 = **member − (20 + 4N)** |
| `+0x14` u32[N] | 各 mip 偏移，level0 = 0 ⇒ **level-1 偏移就是 level0 的字节数** |
| `+0x14+4N` | **像素数据起点**（level0 在前） |

三条独立证据互相闭合（任一条不符即 `PackError`，不猜）：头部宽高、mip 表的 level-1 偏移、
`w*h*bpp`；且 `member − (20+4N)` 与 `+0x10` 逐字节相等（em071_02 89656−56、koke00 701504−64、
kumo01 13876−52、sky09 24116−52 全部精确成立）。

旧解析器**根本没读宽高**：它用"24 字节头之后的尾部字节数"推出 `edge = 1 << (levels-1)`，
即一律当正方形。后果有两条，都在真机上看得见：

1. **11 张非正方形贴图被直接判为"头不自洽"而丢包**——其中 `m24a01d-iseki05` 1024×512 带
   **33,794 个三角形（约占 stage 三分之一）**，`iseki08` 3,474、`sky07` 60、`kumo01/03`、
   `enkei03/04`、`rock03`、`wall03`、`tuta00`。它们的全部几何去采样了别的图。
   现在 `stage/m24d/a01.arc` 的 **41/41 张全进包，0 张截断**（14,712,832 B／预算 24 MiB）。
2. **像素起点错了**：载荷从 `+0x14+4N` 开始，而不是 `+0x18`，于是每张图的 level 0 都被提前
   `4N−4 = 28..40` 字节切走。1024 方图 N=11 → **偏移 40 字节 = 半个 BC 块**，整幅图的块边界
   全错——这就是"贴图都不正常"。

另外两条同批修复：

- **舞台 UV 不再重写**。v43 因为"整弧只有一张图"改成 `u=(x_model+1)*8` 平面投影，把解码出的
  逐 prim UV 全扔了；v44 之后每个 prim 已有自己的图，于是保留资产 UV
  （**74 个 prim 里 62 个有真实 u16/s16 UV**，12 个用派生回退）。
- **坐标轴图标**：半透明黑底那张 quad 把 **identity 矩阵**写进了顶点默认 uniform buffer，而这个
  buffer 不是按 fragment program 绑定的——切回原 program 并不会恢复 gizmo 矩阵，于是三条轴
  全用 identity 画，从面板正中射出（Z 在该视角被压成一点，看着就是"没有蓝线"）。现在黑底画完
  立刻重传 gizmo 矩阵。
- **被 GXM 拒绝的贴图不再让整场退出**：非正方形图是这条管线第一次送进 `InitLinear` 的，一张被拒
  就用白块替换（该 mesh 画成纯白，屏幕上不可能看漏）并计数打日志，避免为一个 sheet 浪费一次上机。

### 设备日志的浮点不可信（影响以往所有读数）

`gs_log` 底层是 `sceClibVsnprintf`，它**线性走 va_list**；按 AAPCS，**排在第一个的 double 会被放到
8 字节对齐的槽位，前面留 4 字节空洞**，于是该处以后每个转换都读错字。实测两例：

- `gizmo bg: alpha=%.2f rc=0x%x` → 打出 `alpha=-0.00 rc=0x3fe19999`，而 `0x3fe19999` 正是 double 0.55
  的**高 32 位**；紧下一行证明 rc 实为 0。
- `orbit target %.3f %.3f %.3f radius=%s` → 三个 0.000 与 `radius=(null)`（那里传的是字面量 `"1.10"`）。

反之 `frame %u yaw=%.2f ...` 因为前面有 `%u` 把游标推到偶数槽，数值才是对的。
v46 起所有浮点经 `gs_fx()`（纯整数格式化，传 `char*`），并且**任何日志行的第一个转换都不再是 `%f`**
（脚本可复核：本文件内首转换为 `%f` 的 `gs_log` 调用数 = 0）。

### v46 产物

`build/vita-vpk/experimental-v86/MHGU-Scene46.vpk`，87,398,633 B，sha256 `08eda546…`，
stamp `aot diagnostic-v46`；pack 17,498,112 B（**44 mesh / 42 贴图 / 0 截断**）；
归档 `switch-1.4-v111`（414 对象）→ `production-native-v111` link rc 0；ELF text 136,520,600 B。

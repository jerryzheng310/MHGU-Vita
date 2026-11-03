# 3DS MHXX 资源格式笔记：ARC0／TEX／MOD／MRL／LMT

更新日期：2026-10-27。输入均为 `references/repacks/3ds_pack/romfs/` 下的只读样本。本文只记录**本轮实际解析并验证过**的字段；未复现的 PICA 状态、shader、蒙皮和动画轨道明确列为未知。机器证据见 `docs/evidence/viewer-2026-10-27/` 与 `docs/evidence/resource-selftest.json`。

## 0. 本页在 PSV 移植中的位置

**定位**：3DS MHXX 资源容器的**技术参数笔记**（ARC0／TEX／MOD／MRL／LMT），全部来自只读
样本解析。它是 PSV 资源桥的**规格输入**，不是运行时实现。

**PSV 接入任务（V2.3 资源桥）**：
- RomFS → 固定外置资源目录 `ux0:/data/mhxx/data` 下的设备文件访问——由原程序发起读取，不由工具预解；游戏资源与程序VPK分开交付，资源不放入VPK；
- ARC0 成员解压在设备侧执行（可先 CPU 解码，再评估 GPU 路径）；
- TEX → GXM 纹理上传（ETC1／ETC1A4 在 SGX543 上是否可直接采样需实测；否则先软解到 RGBA）；
- MOD／MRL／LMT → 原渲染资源桥：几何缓冲、材质参数、动画轨道。

**验收产物**：设备侧解码结果与宿主查看器 golden 哈希一致；一张由原数据驱动的真实画面。
**边界不变**：本文的所有结论都是结构级的，**静态解析器完成不等于 runtime 已通**。

## 1. ARC0 容器

所有 12,255 个主 RomFS `.arc` 都是同一布局（`docs/evidence/review-3ds-arc.json` 与本轮 `arc.py` 全量扫描一致）：

| 偏移 | 类型 | 含义 |
| ---: | --- | --- |
| `0x00` | char[4] | `ARC\0` |
| `0x04` | u16 | 版本，全部样本为 `0x11` |
| `0x06` | u16 | 成员数 |
| `0x08` | u32 | 保留，0 |
| `0x0C` | entry[count] | 每项 80 B |

成员项：

| 偏移 | 类型 | 含义 |
| ---: | --- | --- |
| `0x00` | char[64] | 反斜杠路径，NUL 填充 |
| `0x40` | u32 | 类型／扩展族哈希 |
| `0x44` | u32 | 压缩长度 |
| `0x48` | u32 | 声明长度（bit 0–28），flags（bit 29–31） |
| `0x4C` | u32 | 负载偏移 |

所有 211,943 个成员实测 flags=2，压缩负载为 **zlib** 流，解压长度等于声明长度。成员范围必须落在文件内且互不重叠。

解压边界与落盘命名（`tools/mhxx/arc.py`）：`member_data` 默认对**声明长度与压缩长度各设 32 MiB 上限**（`Arc(path, max_member_size=…, max_compressed_size=…)` 可调），超上限的成员在解压前即报错；解压以 `declared_size + 1` 为 `max_length` 并检查流是否结束，因此**截断的 zlib 流与解压后的尾随字节都会被拒绝**，输出长度不等于声明长度同样报错。`extract` 的输出名为 `<成员路径（反斜杠→/）>.<8 位类型哈希>`，同名同类型哈希时再追加 `.<序号>`；路径穿越、绝对路径、软链逃逸与已存在的目标文件均报错，**不覆盖已有文件**。回归证据 `docs/evidence/arc-safety-test.txt`：17/17 单测通过，真实 `arc/weapon/w07/119.arc` 提取 6 个文件，同名成员 4/5 分别以 `ken119.2749c8a8`（MRL）与 `ken119.58a15856`（MOD）保留。上限之外的输入仍需逐样本验证，不把该路径视为无界。

本轮全量扫描结果：12,255 包、211,943 成员、271 个类型哈希、flags `{2: 211943}`、版本 `{0x11: 12255}`、越界 0。样本 `arc/weapon/w07/119.arc` 6 成员（4 TEX、1 MRL、1 MOD），`arc/enemy/em001_00.arc` 546 成员，`arc/stage/m11d/m11d.arc` 80 成员。

样本中观察到的类型哈希：TEX `0x241f5deb`、MRL `0x2749c8a8`、MOD `0x58a15856`。类型哈希与扩展族的完整映射尚未建立，**不能只凭哈希判断全部资源语义**。

## 2. TEX（MT Framework 3DS texture）

### 2.1 头与 mip 表

样本版本为 `0xA6`，头 16 B：

| 偏移 | 类型 | 字段 |
| ---: | --- | --- |
| `0x00` | char[4] | `TEX\0` |
| `0x04` | u32 | version:0–11，unknown:12–23，sizeShift:24–27，cube:28–31 |
| `0x08` | u32 | mipCount:0–5，width:6–18，height:19–31 |
| `0x0C` | u8/u8/u16 | textureCount／colorType／unknown |
| `0x10` | u32[mipCount×textureCount] | 每个 mip 的起始偏移 |

`pixel data` 起点 = `0x10 + 4×mipCount×textureCount`；`cube == 6` 时头部先多 0x6C 字节且 `height *= 6`（本轮样本 cube=2，未验证立方体）。第 0 个 mip 的长度 = `offsets[1] - offsets[0]`（`mipCount > 1`），否则到文件尾。

### 2.2 colorType

| 值 | 含义 | 本轮验证 |
| ---: | --- | --- |
| 1 | 16bpp 4444 ABGR | 未抽样 |
| 2 | 16bpp 1555 ABGR | 未抽样 |
| 3 | 32bpp 8888 ABGR | 未抽样 |
| 4 | 16bpp 565 BGR | 未抽样 |
| 5 | 8bpp L | 未抽样 |
| 6 | 新于 MHX 的未知格式 | **不支持**（em001 有 1 个成员触发） |
| 7 | 16bpp 88 AL | 已解析，样本可出图 |
| 11 | ETC1，8 B/block | 已出图并目视核对 |
| 12 | ETC1+4bit alpha，16 B/block | 已出图并目视核对 |
| 14/15 | 4bpp L | 未实现 |
| 16 | 8bpp L | 未抽样 |
| 17 | 24bpp 888 BGR | 已解析，样本可出图 |

非 ETC 格式按 PICA 的 8×8 tile 去块；ETC1/ETC1A4 的 block 顺序使用参考实现（每个 8×8 tile 内 2×4 个 4×4 block，索引 bit 与 modifier table 按 ETC1 规范）。ETC1A4 的每块布局为 `alpha_part1(4B) + alpha_part2(4B) + pixel_indices(4B) + block_info(4B)`。

### 2.3 样本与 golden 哈希

| 样本 | 尺寸 | 格式 | mip | 解码 RGBA SHA-256（前 16） |
| --- | --- | --- | ---: | --- |
| `weapon/w07/swo119/swo119_BM` | 128×256 | ETC1A4 | 4 | `c56856c1e6a7a420…` |
| `weapon/common/env_w033_BM` | 64×64 | ETC1 | 3 | `602355d5fe7c6fca…` |
| `em001_00_BM` | 512×512 | ETC1A4 | 6 | `a779991a0051e8fa…` |
| `em001_00_NM_MIRROR` | 1024×512 | ETC1 | 5 | `b76f3c45acdcc7e3…` |
| `m11a02d-su00_BM` | 256×256 | ETC1 | 5 | `47f7b752c413cc25…` |

目视核对：武器贴图为纵向 atlas，含 alpha 区域；`NM_MIRROR` 呈典型法线贴图蓝紫色；怪物、岩石贴图细节连贯。完整哈希在 `tools/mhxx/selftest.py`。这些 golden 哈希由**当前同一 `tex.decode_rgba()` 实现**生成（`make_evidence.py` 与 `selftest.py` 共用该函数），只是回归基线；仓库内无独立解码器，也没有 PICA 输出对照，故不构成解码正确性的独立证据。

未知：colorType 6、L4、立方体布局、mip 之外各 textureCount>1 的偏移语义。

参考：[mhff wiki: MH4U rTexture Format](https://raw.githubusercontent.com/wiki/svanheulen/mhff/MH4U-rTexture-Format.md)、[Zheneq MT Framework 3DS TEX 插件](https://raw.githubusercontent.com/Zheneq/Noesis-Plugins/master/fmt_mtframework_3ds_tex.py)（2026-10-27 查阅）。

## 3. MOD（网格）

### 3.1 头

样本版本 `0xE6`，头 0x70 B：

| 偏移 | 类型 | 含义 |
| ---: | --- | --- |
| `0x00` | char[4] | `MOD\0` |
| `0x04` | u16/u16 | version／jointCount |
| `0x08` | u16/u16 | primitiveCount／materialCount |
| `0x0C` | u32×6 | totalVertex／totalIndex／totalPolygon／vertexBufferSize／unknown／unknownCount |
| `0x24` | u32 | envelopeCount |
| `0x28` | u32×6 | offJoints／offUnknowns／offMaterials／offPrimitives／offVertexBuffer／offIndexBuffer |

### 3.2 primitive（48 B）

| 偏移 | 类型 | 含义 |
| ---: | --- | --- |
| `0x00` | u16/u16 | flags／vertexCount |
| `0x04` | u32 | bit12–23 = materialId |
| `0x08` | u8/u8/u8/u8 | unknown／unknown／vertexSize／vertexType |
| `0x0C` | u32 | vertexStart |
| `0x10` | u32 | vertexBufferOffset |
| `0x14` | u32 | unknown（样本恒为 `0xd6784014`） |
| `0x18` | u32 | faceStart |
| `0x1C` | u32 | faceCount |
| `0x20` | u32 | unknown |
| `0x24` | u32 | mesh id（低 16 位） |
| `0x28/0x2C` | u32 | unknown |

顶点 stride 由 `vertexSize` 给出（样本 28）：`f32 x/y/z`（0–11）、4 B 未知（可能是压缩法线，未验证）、`f32 u/v`（16–23）、4 B 骨骼权重／索引候选（24–27）。索引是 u16；`faceCount` 个索引组成 triangle strip，`0xFFFF` 为 restart，索引为绝对索引，读取时减去 `vertexStart`。`mod.py` 按 `faceCount` 读取并**不过滤退化三角形**，因此下表的三角形数是条带候选数（含退化）。实测 `ken119` 的 1,419 个候选中有 565 个退化，`em001_00` 的 14,076 个中有 7,882 个退化，而这两个索引缓冲中 `0xFFFF` 出现 0 次——退化数量与“额外一个 padding 索引”无关（该解释已作废）。渲染器按面积丢弃退化三角形。

### 3.3 实测

| 样本 | 顶点 | 条带三角形候选（含退化） | 其中非退化 | primitive | 材质数 |
| --- | ---: | ---: | ---: | ---: | ---: |
| `weapon/w07/119.arc` / `ken119` | 735 | 1,419 | 854（= header `totalPolygonCount`） | 5 | 4 |
| `em001_00.arc` / `em001_00` | 6,877 | 14,076 | 6,194（= header `totalPolygonCount`） | 26 | 4 |
| `em001_00.arc` / `em001_00_tail` | 671 | 1,352 | 未拆分 | 2 | 1 |
| `m11d.arc` / `m11a02d-k01` | 131 | 246 | 未拆分 | 2 | 2 |

武器与怪物主模型在 bind pose 下直接按原始顶点渲染即可辨认（武器为刀，怪物为飞龙），说明主模型顶点在同一模型空间。stage 的每个 chunk 单独渲染正常，但把 14 个 MOD 直接相加会出现错位——每个 chunk 的放置／joint 变换尚未应用。header `totalPolygonCount` 与**非退化**三角形数精确相符（武器 854、em001 6,194），而不是与条带候选数相符；tail 与 stage 样本尚未做退化拆分，仍按含退化候选数记录，不猜测净数。

未知：joint 段（4 个 section）的变换语义、蒙皮权重、压缩法线、vertexType 全表、stage 放置矩阵。

参考：[mhff wiki: MH4U rModel Format](https://raw.githubusercontent.com/wiki/svanheulen/mhff/MH4U-rModel-Format.md)、[Blender MOD 导入器](https://gitlab.com/svanheulen/mhff/-/blob/master/n3ds/io_import_scene_mod.py)（2026-10-27 查阅）。

## 4. MRL（材质／资源表）

头 0x1C B：

| 偏移 | 类型 | 含义 |
| ---: | --- | --- |
| `0x00` | char[4] | `MRL\0` |
| `0x04` | u32 | version（样本 32） |
| `0x08` | u32 | section 2 count |
| `0x0C` | u32 | section 1 count |
| `0x10` | u32 | unknown |
| `0x14` | u32 | section 1 offset |
| `0x18` | u32 | section 2 offset |

Section 1 每项 76 B：`u32 typeHash, u32 unknown, u32 unknown, char[64] path`。样本中 `typeHash=0x241f5deb` 的项是 TEX 路径；type 0 的项 path 区是二进制，不是文本。`119.arc` 的 section 1 有 7 项（4 个 TEX 路径），section 2 有 4 项，与 MOD 的 4 个材质数一致。

材质名（MOD 128 B 表）→ 漫反射 TEX 的绑定目前是**启发式**：非 env 材质取第一个非 env 贴图，`env01/env02` 按序号取 env 贴图；`em001_00` 的四个材质都绑定 `em001_00_BM`。section 2 的内部字段（贴图索引、UV 变换、alpha/blend 参数）**尚未解析**，因此绑定结果只保证“贴图能出图”，不保证与原材质完全一致。

依赖抽样：三个样本共 125 条 MRL 纹理引用；119 与 em001 全部 121 条可在同 ARC 内解析，`m11d.arc` 有 1 条 `system\texture\DefaultCube_CM` 不在本包（外部依赖），另有共享材质仍待补。完整清单见 `docs/evidence/viewer-2026-10-27/deps-summary.json`。

## 5. LMT（动作容器，仅清单）

样本头：`LMT\0` + `u16 0x43` + `u16 0x1F` + `u32 0` + `u32 firstRecord`（0x90）。从 `0x0C` 起是 u32 记录偏移表，相邻差 0x40；每个记录 64 B，按 16 个 u32 原样保存。`em001_00.arc` 有 6 个 LMT：5 个主动作（30／26／18／26／17 条记录）和 1 个 `em_option`（1 条）。

上述记录条数是 `lmt.py` 用“后续 u32 是否等于 `first + n*0x40`”这条等差探测推断出来的**启发式结果**（头 `+06` 的 u16 观测为 0x1F，未当作数组计数使用），**不是已恢复的记录表规格，更不是动画通过**。

记录内可见 `f32 1.0`（word 12）和递增偏移（word 14），但 track／keyframe 编码未解码，**不声明动画可播放**。下一步需要独立核对 LMT 的轨道类型和采样函数，再谈 P1B 的动画验收。

## 6. 复现

```bash
cd /root/MHGU-Vita
python3 tools/mhxx/fix_inputs.py                    # P0 派生输入 + manifest
python3 tools/mhxx/selftest.py                      # ARC/TEX/MOD/MRL/LMT + P0 + 渲染
python3 tools/mhxx/make_evidence.py                 # 证据图与 JSON
python3 tools/mhxx/viewer.py render <arc> <outdir> --yaw 30,90
cd tools/mhxx && python3 -m unittest -v test_arc.py   # ARC 有界解压／提取命名回归（见 docs/evidence/arc-safety-test.txt）
```

## 7. 边界

- 没有原游戏运行、PICA 捕获、PSV 真机或帧时数据。
- 没有独立参考解码器或参考运行对照；`docs/evidence/resource-selftest.json` 的 52/52 是 2026-10-27 那一次回归运行的快照（P0 部分只读 manifest 标志，不重算输出哈希），不是最新全套复测。
- 没有 shader／光照／阴影／法线贴图／蒙皮／动画。
- 没有完成 MRL section 2、LMT 轨道、TEX 全部 colorType、MOD joint 段。
- 渲染图用于确认“解析出的几何与贴图能对应真实资源”，不是像素级还原。

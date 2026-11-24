# 原 SPK：由 key 查实际 VS／PS

MHGU 1.4.0 Switch 的 `AppShaderPackage.mfx` 是名字、技术和参数的记录表。`TGUI`（记录 `0xb18`）第二个 variant 的阶段字段是 `0xc6617978`／`0xe2da197c`，其低 12 位是 **MFX** 中 `VS_GUI_Texture`／`PS_GUI_Texture` 的记录号。**不是 SPK 描述符下标。** 过去在 SPK 描述符 `2424`／`2428` 找到的是真实 shader 数据，但不能据数字相同把这两块认成原标题 shader。

## 原查找路径

`main` guest 地址以 `0x200000` 为基址。`0xa7b520 → 0xdd993c` 通过 MFX 技术和 variant 选择原始阶段记录。`0xdda124` 形成有序 word 向量：先取非零的四个 stage override（保留高 20 位、低 12 位换为槽号），再取 flags word，然后按阶段顺序遍历实际选择的依赖；`0xddb364` 对 type-2 函数写非零的高 20 位，非函数依赖追加非零完整 word（`0xddb50c` 等）。`0xdd8c00…0xdd8e74` 根据 MFX `+0x38` 的列表构造运行时依赖表，以类型 2 在先、其余在后的次序分组。选中的完整 word 不是 MFX 下标。比如，`0x742b6c…0x742ba4` 给 `tGUIBaseMap` 写 `0x5be8c000 | [textureLow+0xc]`，后者是原 low texture flags 的一部分。

- `0xdda358…0xdda38c`：FNV-1，seed `0x811c9dc5`，乘数 `0x01000193`；每个 word 先 XOR `0x14da14da`，再从低到高处理 4 字节，结果为 key lo32。
- `0xdda2d4…0xdda318`：每个 word 从高到低喂原 CRC32 表，取内部状态（`zlib.crc32(big_endian_words) ^ 0xffffffff`），结果为 key hi32。
- `0xdda3a4` 依次查已加载的 SPK；`0xee1ba4` 用 `lo32 & 0xfff` 选 bucket，比较两半 key，按 `{lo32, hi32, next, program}` 链查找。未知 key 不冒认最近的程序。

## root SPK 结构（文件偏移）

`0x2c` 起是 metadata，`u32@0x28` 指向 code 段（本文件 `0xdf20c`），`u32@0x24` 是该段长度。metadata `+0x28` 是 4,096 个 bucket；`+0x24` 是相对 metadata 的 16B key 记录表偏移。非零 bucket 读到 0 即为空；bucket 0 的 raw 0 是 record 0，首先沿它的 next（本文件 6176），并不是空。原加载器 `0xee21bc` 对 bucket 0 单独处理，原查找拒绝全零 key。其余链上的 next 0 为结束。此文件有 6,311 个非零 key 和 1 个 sentinel。

程序记录=`metadata+0x4028+(program & 0x7fffffff)*0x48`；记录 `+0x20`／`+0x24` 选择 VS／PS 下标。metadata `+0xc`／`+0x10` 分别给两个描述符表的相对偏移；每项 12B `{flagsSize, unknown, codeOffset}`。`codeStart+codeOffset` 是块首，`(flagsSize>>12)*4` 与此 SPK 的相邻描述符块间距一致。它描述整块，不把头部或末尾填充当成 SASS 指令。

`tools/mhxx/inspect_title_spk.py --spk <root.cpu> --key 0x8ab7e000 0xf9b22454` 验证了 bucket 0 → record `6176` → program `6175` → VS `6175`、PS `6167`。另两个已核样本 `0xfb48fcfc:0x62a40ffa` 和 `0x8992ad6c:0x62c2aa39` 分别指向 program `2424`、`2428`，各自的两阶段来自**同一个 program**，不能跨样本拼配。工具也接收显式有序 `--key-words`，只报告元数据和 SHA，不输出代码段。查表通过不等于原 TGUI 已在设备上选择或执行该程序。

## 已命中的 TGUI Texture 2D 程序

`0xd361ac` 把 `IAGUI` (`0xfc6e2051`) 放入 stage override 0 `[draw+0x1c8]`；`0xd366e8` 把默认 `FGUICalcPosition` 换成其 2D 实现，key 贡献 `0x30c10000`。给定其它 override 与 flags 为 0，原 sampler 对应 `0x7419e4` 的 wrap/​clamp 函数替换，且 `tGUIBaseMap` 低位 flags 为 0，以下**有序 word** 确实命中 root SPK。公共前缀为 `fc6e2000 00000000 c6617000 30c10000 e2da1000`。

| 后缀（hex） | key lo:hi | program | VS／PS 描述符 |
|---|---|---:|---|
| `5be8c000` | `1d3c7246:960f97f8` | 3688 | 3688／3685 |
| `36b67000 5be8c000`（wrap） | `91096496:77b35083` | 2952 | 2952／2952 |
| `c4571000 5be8c000`（clamp） | `2668b51f:67dee14d` | 2550 | 2550／2550 |
| `36b67000 5be8c000 adf08000`（wrap＋颜色缩放） | `93711a03:a39f04c2` | 4035 | 4035／4031 |

前 3 个样本的 VS 指令区逐字一致（480B，起于各块 `+0x8e8`，终止在 `EXIT`）。PS 分别是 176／304／216B，颜色缩放 wrap 为 384B。`0xee25bc…0xee25dc` 将 program `+4` 指到 metadata `+0` 的 8B 绑定描述数组、`+0x40` 指到 metadata `+4` 的 u32 MFX ID 数组。wrap／clamp 对的 VS 常量 `c3`..`c6` 按 ID 为 `CBGUIMatrix`（`0x2d7`）、`CBGUIGlobal`（`0x2d6`）、`CBViewProjection`（`0x16f`）、`CBGUICoord`（`0x2db`）；PS 的 `c3` 为 `CBGUICoord`，颜色缩放变体还取 `c4` 为 `CBGUIColor`（`0x2d9`）。这证明原 2D shader 的二进制身份，尚未证明某次设备帧的完整状态，也未启用 GXM draw。

### 2D 数学语义

用 `M=fGUIMatrix` 的 16 个原顺序浮点数、`G=fGUIWMatrix` 前四个浮点数、`P=CBViewProjection`（下标为**字节**偏移）。`VS 0x104fe38` 的位置是：

- `x' = x*M[0] + y*M[4] + z*M[8] + M[12]`，`y' = x*M[1] + y*M[5] + z*M[9] + M[13]`。
- `pos.xy = (x'*G[0]+G[2], y'*G[1]+G[3])`，`pos.z = min((P[0x128]-M[14]*P[0x118])/(P[0x12c]-M[14]*P[0x11c]),1)`，`pos.w = 1`。这是原 clip 坐标；Vita 的 viewport 方向另按实机证据处理。
- 三个输入语义依次是 position XYZ、color XYZW、UV；shader 不交换颜色通道，不能从 SASS 推断输入布局如何拆 packed color。UV 在 VS 逐分量乘原 `fGUIInvTextureSize`，颜色直接插值。

原 `0x742d08…0x742dcc` 写 `CBGUICoord` 首四项 `lo_u,lo_v,hi_u,hi_v`（由 entry 的像素字段乘原尺寸倒数），`+0x10/+0x14` 写两个倒数。PS 默认路径采样已归一化的 UV；wrap 对每轴取 `P=hi−lo`，采样 `lo+uv−P*floor(uv/P)`（`0x28c89e8+0x48/+0x50` 的 FADD **negB=1**，不是相加）；clamp 采样 `max(lo,min(uv+lo,hi))`。PS 采样结果逐通道乘插值颜色；已核的颜色缩放 wrap 在乘积上再做 `color*scale+ambient`。不同原变体（遮罩、3D、字形、Blend/Polygon）不由这些结论覆盖。

## SASS 反汇编已固化为可复现工具

上述 2D 数学当初是用一次性脚本推的，脚本随 `build/` 丢失后结论一度不可复现。现在由 `tools/mhxx/spk_sass.py`（已正常跟踪，`git check-ignore --no-index` rc=1）提供：

```sh
R=build/native-title-v243
SPK=$R/native-cpu/members/7dea1d84f3e64d1a79df8f7a4d7bdf063643e996de6cfab95e7c5d782f8b795e.cpu
python3 -B tools/mhxx/spk_sass.py --spk "$SPK" --program 3688            # 自动取 +0x20/+0x24 的 VS/PS 块
python3 -B tools/mhxx/spk_sass.py --spk "$SPK" --block 0x104fe38 --header-size 0 --label VS
python3 -B tools/mhxx/spk_sass.py --reconcile references/SUYU-GURecomp/src/shader_recompiler/frontend/maxwell/maxwell.inc
```

回归结果（`title-spk-sass-regress-v1`）：对 `title-spk-real-gui-opcodes` 的 **5/5 个块、205 行逐行一致**（指令区地址、64 位原字、助记符、EXIT 段长度与 SHA-256 全同），`--reconcile` 对 `maxwell.inc` 是 `280/280 diffs=0`。工具对未识别 opcode 打印 `UNKNOWN(0x…)`而不猜助记符，未建模的操作数只出助记符。唯一修模处：初版位掩码只对 `1` 置位（漏算固定 `0` 位）导致匹配过松，改为 `0/1` 皆置位后才与基准一致。

## glyph（TGPUParticle）候选程序的 VS/PS 数学

IA 键 `0x77562000` 的 8 个候选中，`title-spk-glyph-programs-v1` 解了 547、6240、731 三个。字节级事实：**VS 547 与 VS 6240 逐字节相同**（1144 B，SHA `229496…`）；**PS 731 与 PS 6240 逐字节相同**；PS 547 ≠ PS 6240，VS 547 ≠ VS 731。

### 八个候选的 VS/PS 家族表

八条 record 的事实来自两处已有证据，不新跑：`title-spk-glyph-cb-identity-v1` 逐条打印了 547/6240/731 的 record 字与 desc/ID 数组，其余五条的 `+8`／`+0x44`／stage 下标见 [title-font-resident.md](title-font-resident.md) 的候选表（同一 census），本轮未逐条重跑它们的 desc/ID 数组。stage 下标即 `+0x20`（VS）／`+0x24`（PS）的十进制值。

| program | record `+8` | `+0x44` | VS 下标 | PS 下标 | desc／ID 数组 | 家族判定 |
|---:|---:|---:|---:|---:|---|---|
| 547 | `0x800002` | 5 | 547 | 547 | `0x7565c`／`0x79d9c` | **本轮渲染** |
| 6240 | `0x800002` | 5 | 6240 | 6232 | `0x7565c`／`0x79d9c`（与 547 同一张表） | **本轮渲染**（与 547 同一对自写 GXP） |
| 731 | `0xc00003` | 6 | 731 | 731 | `0x7591c`／`0x7a280` | 受审候选，计数不渲染 |
| 2120 | `0xc00003` | 6 | 2120 | 2120 | 自带一条 desc/ID 表（本轮未逐条打印；同 731 一样多一个 `CBFog`） | 受审候选，计数不渲染 |
| 2500 | `0xc00003` | 6 | 2500 | 2500 | 同上 | 受审候选，计数不渲染 |
| 4551 | `0xc00003` | 6 | 4551 | 4551 | 同上 | 受审候选，计数不渲染 |
| 5027 | `0xc00003` | 6 | 5027 | 5027 | 同上 | 受审候选，计数不渲染 |
| 1118 | `0xc01004` | 7 | 1118 | 1118 | 另表（`tFogTableVTF`，VS 也 `TEXS=1`） | 受审候选，计数不渲染 |

判定口径（写进 `src/aot/hle/title_glyph_capture.c`，不是注释里的意图）：547 与 6240 共用 desc/ID 表且 `+8`/`+0xc`/`+0x44` 与五条 desc 字、五个 MFX ID 全等，故**一对自写 GXP 覆盖两者**——理由是共享 VS 把 `v1.rgb` 钉 0、`v2.rgb` 钉 1，使两个 PS 语义恒等（见下）；其余六个候选各有不同的 desc/ID 表或额外的 `CBFog`/`tFogTableVTF`，本轮只按 program index 计数；不在这八条之内的 program 属未受审，直接拒绝并另计。运行期区分 547 与 6240 只能用 program index（PS desc 547 vs 6232），本项目路径不需要区分，因为二者的数学在这一路径上恒等。

共享 VS（547/6240）：

- 位置：`pos = c4[0x00..0x2c]（列主序）· (v0.xyz + axis) + c4[0x30..0x3c]`，每分量累加顺序是 y→x→z→平移。
- `axis = sinP·(c4[0xc0],c4[0xc4],c4[0xc8]) + cosP·(c4[0xb0],c4[0xb4],c4[0xb8])`，角 = `i2f(v2.w)·(≈2π/4096)`，半长 = `v3.xy·c3[0x18]·0.5·(i2f(v2.x)/256)`。
- UV（**图集行列与 V 翻转都在 VS**）：`t = min(i2f(v2.y), c3[0x20])`、`k = floor(t·rcp(c3[0x1c]))`、`u = (rem·c3[0x18] + c3[0x10] + cornerU·c3[0x18])·c3[0x8]`、`v = (k·c3[0x18] + c3[0x14] + (1−cornerV)·c3[0x18])·c3[0xc]`，其中 `corner = c·0.5 + 0.5`。
- 颜色：输出 `v0.rgb = v1.rgb(UNORM)·i2f(v2.z)/256`、`v0.a = v1.w`；并把输出 `v1` 钉为 0、`v2.xyz` 钉为 1、`v2.w` 钉为 0。

PS：两者均只一次 `TEXS`（sampler 字段 = 8），无 `KIL`/`ISETP`/`FSETP`，因此**无 discard、无 alpha test、无 fog，PS 内也无 wrap/clamp**（MUFU 仅 rcp）。

- 547：`rgb = sample.rgb · col.rgb · c3[0x0]`，`a = sample.a · col.a`（alpha **不**乘 `c3[0x0]`）。
- 6240：`rgb = (sample.rgb · v0.rgb · v2.rgb + v1.rgb) · c3[0x0]`，`a = sample.a · v0.a`。

**可否合并：可以。** 因为共享 VS 把 `v1.rgb` 钉为 0、`v2.rgb` 钉为 1，6240 的 PS 与 547 语义恒等，差异只剩常量（`c3[0x0]`、图集／矩阵常量、sampler 字段 8）；运行期要区分只能用 program index（547 vs 6240，PS desc 547 vs 6232）。**731 不能并入**：它的 VS 额外读 `c5[0x0..0x1c]` 并写真实的 `v1.rgb`（把 fog/blend 折进 varying），尽管它的 PS 与 6240 逐字节相同。

CB 具名与 IA 覆盖已由 `tools/mhxx/spk_cb_identity.py` 闭合到静态可行边界（`title-spk-glyph-cb-identity-v1`，工具固化后重跑 stdout 逐字节相同）：547/6240 共用 desc/ID 表，VS `c3=CBGPUParticleTex(48B)`、`c4=CBViewProjection(432B)`；731 多 `CBFog(80B)` 且 `c5=CBFog`。VS 的 13 个 ALD 是 4 个属性槽 v0.xyz/v1.xyzw/v2.xyzw/v3.xy，分量数 3/4/4/2 恰合 stride-32 IA 前 4 元素；@28 R32_SFLOAT 不读，无 ≥v4 读，因此不需要第二路 IA。仍未证：element→attribute index 的实际绑定、buffer base/stride 实值、rgba8 通道序、设备帧选中哪个候选；FSETP compare-op 位域与 TEXS 维度字段仍按上述推断。PS `c3[0x0]` 已静态收窄到 CBHDRFactor，但 bank 编号仍属推断，见下节。

## glyph CB 的原写入者（静态已核）

`tools/mhxx/glyph_cb_writers.py`（已固化，重跑输出与 `title-glyph-cb-original-writer-v5` 逐字节相同）追原 deferred-command 发射链：

- **CBGPUParticleTex（48B）**：唯一写入者是 glyph 绘制内联代码 `0xd9519c…0xd95260`，块由同一函数在 ctx 环 bump 分配（`[[ctx+8]+0xbd8]`，size bit0＝待 CPU 拷），命令槽 `ctx+0xec+0x30c00+12·[ctx+0x64]` 由 `0xd950b8` 打 id `0x2f6`。来源链：E=arg0+r5·0x68（glyph 批记录，同一条记录还供 VS 顶点流与 IB），P=[E+0x24]（字体／图集对象）：`+0x00/0x04=f32(u32[P+0xdc]/[P+0xe0])`（P==0→0），`+0x08/0x0c` 为 `[P+0xd4]/[P+0xd8]` 位拷贝，`+0x10/0x14=f32(s32[E+0x28]/[E+0x2c])`，`+0x18/0x1c/0x20=f32(u32[E+0x30]/[E+0x34]/[E+0x38])`。自写 host 照此填 48B 即可，不经 `0xa86cbc/0xa7a8a0`。E/P 的生产者（文本排版／图集构建 pass）未继续上溯，字段语义只证到偏移与有／无符号转换。
- **CBViewProjection（432B）**：`0x00–0x3c` 由全 .text 唯一 id-0x16f 发射点 `0xb6bf7c` 写（payload {[ctx+0xd7c],[ctx+0xd80]}），是运行期算出的 4x4；2D 与 glyph 同一写入者（glyph ordinal 1→c4，2D ordinal 2→c5）。**0xb0–0xc8 静态不可定**：该发射器从不写 0x40 以上；唯一成组写这 6 个偏移的是状态对象构造器 `0xb6c878…0xb6c960` 的默认值（0/0/0、16.0、0.125、0.35），不是 CB 存储；原程序是否读到 bump-ring 残留只能靠一次 Draw dump 判定。
- **PS c3[0x0] 静态收窄到 CBHDRFactor（16B，id 0x177）**：描述符 w0=len<<16|ordinal<<6|stageSlot，547 的 VS CB 数=2，CBHDRFactor ordinal=2≥2 且 stageSlot=0 ⇒ PS bank c3（SSLinear 是 sampler state 非 CB；2D 控制程序 3688 的 ordinal/stageSlot 0..3 ↔ c3..c6 与已冻结映射自洽）。写入者 `0xacec2c`（兄弟 `0xdd3a3c`）写 4 float：`0x00=1/(s20·s18)`、`0x04=s20·s18`、`0x08=1/s18`、`0x0c=s18`，s20=[obj+0x12c]、s18=([obj+0x50]==0?1.0:[obj+4·[ctx+0x168]+0xa4])——只乘 rgb 的 HDR 因子，语义吻合。**PS bank 编号仍属推断**，需一次原 Draw 的 bank→buffer 比对定案。

最小断点集（一次原 glyph Draw 即可）：`0xd950ec` 读 [ctx+0x19b4]/[ctx+0x19b8] dump 48B；`0xb6bfbc` 读 [ctx+0xd7c] dump 432B（看 0xb0–0xc8 是否残留）；`0xacecb8` 读 [ctx+0xdbc] dump 16B；`0xd960a8`（bl 0xa82760）比对命令里 CB 基址与上述三个 cpuAddr。

## E/P 批记录的生产者（静态已核）

`tools/mhxx/glyph_batch_producers.py`（已固化，重跑输出与 `title-glyph-batch-producers-v2` 逐字节相同）：

- **入口**：全镜像 ARM+Thumb 扫描无直接分支到 `0xd9488c`；唯一取地址值是镜像偏移 word `0xb9488c`，只在 guest `0x199523c`（R_ARM_RELATIVE），即方法表 `0x1995228` 的 **+0x14** 槽（+0x00/+0x04=0，type_info=0 无 RTTI）。同表 +0x08=`0xd9cbc4`（记录 setter）、+0x20/+0x24=`0xd94320`/`0xd9435c`（清 E+0x24）。派发者形状同构，**身份静态不可辨，需 0xd9488c 的 LR 断点**。
- **E 索引**：`E = arg0 + [ctx+0x50]·0x68`，索引是每次调用的 [ctx+0x50]，不是循环；quad 数被 [E+0x18] 夹住，`[E+0x20]!=1` 直接返回 0。
- **E+0x24…0x38 唯一写入者 = `0xd9cbc4`**（排版 pass 经方法表 +0x08 调）：纯拷贝——r2=P 存 +0x24，[r3]/[r3+4]（2×s32）存 +0x28/+0x2c，三个栈 u32 存 +0x30/+0x34/+0x38。`0xd94320/0xd9435c` 把 E+0x24 清 0，这就是 CB 填法里 **P==0 分支的成因**。
- **VB 不在 E 里**：`0xd95fd4` 经 [ctx+0xcc]→[+0x14] 取 VB 基址写 ctx+0x124，stride 0x20 写 ctx+0x134；IB 从 [ctx+0x5c] 每 quad 写 `{0,1,2,3,0xffff}`（10B/quad）。
- **P = 图集纹理对象**（resident.arc font_festa 页的 rTexture，非字体度量对象）：全 .text 只有 `0xd4e248`/`0xd51500` 同时写 +0xd4/+0xd8 为 float、+0xdc/+0xe0 为 int：宽=描述符 ubfx bits6..18、高=>>19，宽再 <<LOD（描述符>>24&0xf）存 +0xdc/+0xe0；`1.0/size` 存 +0xd4/+0xd8。与 CB 的位拷贝／vcvt 填法及 VS 用 c3[0x8]/c3[0xc] 作倒数自洽。

**数据合同**：可离线＝P 的四项度量（页宽高＋LOD 算出）；必须运行期从原排版 pass 取＝E+0x28/0x2c（单元原点）、E+0x30/0x34/0x38（单元尺寸／行除数／行上限，即 VS c3[0x18]/0x1c/0x20）、quad 数、动态 VB（stride 0x20）与 IB。字段语义名（cell 原点／尺寸／行限）系依 VS 公式推断而非指令可证；P 类名无 RTTI 佐证。最小断点集：`0xd9488c`（LR、r0..r3、[ctx+0x50]、ctx+0x124/0x134/0x14c）、`0xd948ec`、`0xd9cbc4`（LR、r2=P、[r3]、[r3+4]、[sp]/[sp+4]/[sp+8]）、`0xd951a4`、`0xd95ef0`、`0xd96094`。

证据：`build/native-title-v243/evidence/{title-spk-original-key-path,title-mfx-table-original-init,title-spk-key-table-census-v2,title-spk-inspector-verify-v1,title-gui-original-ia-binding,title-spk-textured-key-candidates-v2-ia,title-spk-textured-verified-keys,title-spk-real-gui-opcodes,title-spk-program-buffer-reloc,title-spk-gui-uniform-identity-v3,title-gui-coord-cbuffer-writer,title-spk-gui-formula-signs,title-spk-sass-regress-v1,title-spk-glyph-programs-v1,title-spk-glyph-cb-identity-v1,title-spk-cb-identity-tool-verify-v1,title-glyph-cb-parent-spot-v1,title-glyph-cb-original-writer-v5,title-glyph-cb-writers-tool-verify-v1,title-glyph-batch-producers-v2,title-glyph-batch-producers-tool-verify-v1}/`。首个 census 把 bucket 0 误作空，少找到一个 key；第一轮 TGUI key 少了 IAGUI，未命中；uniform 表首轮把所有 ordinal 当成连续、第二轮漏设 Python 路径；原失败记录保留。

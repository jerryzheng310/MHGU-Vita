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

证据：`build/native-title-v243/evidence/{title-spk-original-key-path,title-mfx-table-original-init,title-spk-key-table-census-v2,title-spk-inspector-verify-v1,title-gui-original-ia-binding,title-spk-textured-key-candidates-v2-ia,title-spk-textured-verified-keys,title-spk-real-gui-opcodes,title-spk-program-buffer-reloc,title-spk-gui-uniform-identity-v3,title-gui-coord-cbuffer-writer,title-spk-gui-formula-signs}/`。首个 census 把 bucket 0 误作空，少找到一个 key；第一轮 TGUI key 少了 IAGUI，未命中；uniform 表首轮把所有 ordinal 当成连续、第二轮漏设 Python 路径；原失败记录保留。

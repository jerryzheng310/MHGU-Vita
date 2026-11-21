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

证据：`build/native-title-v243/evidence/{title-spk-original-key-path,title-spk-original-key-inputs,title-mfx-table-original-init,title-spk-gui-texture-word,title-spk-key-table-census-v2,title-spk-inspector-verify-v1}/`。首个 census 把 bucket 0 误作空，少找到一个 key；失败记录保留。

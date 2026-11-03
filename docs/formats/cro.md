# CRO／CRS 静态结构笔记（P1A）

更新日期：2026-10-27。解析器：`tools/mhxx/cro.py`；图与验证：`tools/mhxx/cro_graph.py`。
证据：`docs/evidence/cro-graph.json`、`docs/evidence/cro-graph.dot`。输入为
`references/repacks/3ds_pack/romfs/modules_MasterRelease/` 下 109 个 `.cro` 与 `static.crs`，只读。

**边界：这是静态表解析。没有装载、链接、重定位写入或执行；候选函数的 ARM/Thumb 模式只是提示，不是运行证据。**

## 0. 本页在 PSV 移植中的位置

**定位**：CRO／CRS 的**静态结构笔记**（109 `.cro`＋`static.crs` 的段／导入／重定位图，
33,451 匿名导入全部落在目标段内）。没有装载、没有链接、没有执行。

**PSV 接入任务（V2.2 模块装载）**：设备端运行时链接器需要按本文的段表与重定位类型把 CRO
映射进 3DS 地址空间模型、解析匿名导入（直接段+偏移，不是命名导出索引）、处理外部／内部
重定位，并在模块卸载时正确回收。目标不是"解析更多模块"，而是**至少一个 CRO 被真正链接并
执行到**。

**验收产物**：PSV 日志中一个 CRO 的装载基址、段映射、重定位条数与执行到达点；以及未支持
重定位类型的 fail-closed 记录。

## 1. 文件布局

前 `0x80` 字节是哈希区；`CRO0` 头从文件 `+0x80` 开始，头字段是 46 个连续 u32（地址 `0x80 + 4*i`）。`FileSize` 字段必须等于文件长度，110 个文件全部通过。

| i | 字段 | i | 字段 |
| ---: | --- | ---: | --- |
| 0 | Magic (`CRO0`) | 23 | ExportIndexedNum |
| 1 | NameOffset | 24 | ExportStringsOffset |
| 2 | NextCRO | 25 | ExportStringsSize |
| 3 | PreviousCRO | 26 | ExportTreeTableOffset |
| 4 | FileSize | 27 | ExportTreeNum |
| 5 | BssSize | 28 | ImportModuleTableOffset |
| 6 | FixedSize | 29 | ImportModuleNum |
| 7 | UnknownZero | 30 | ExternalRelocTableOffset |
| 8 | UnkSegmentTag | 31 | ExternalRelocNum |
| 9 | OnLoadSegmentTag | 32 | ImportNamedTableOffset |
| 10 | OnExitSegmentTag | 33 | ImportNamedNum |
| 11 | OnUnresolvedSegmentTag | 34 | ImportIndexedTableOffset |
| 12 | CodeOffset | 35 | ImportIndexedNum |
| 13 | CodeSize | 36 | ImportAnonymousTableOffset |
| 14 | DataOffset | 37 | ImportAnonymousNum |
| 15 | DataSize | 38 | ImportStringsOffset |
| 16 | ModuleNameOffset | 39 | ImportStringsSize |
| 17 | ModuleNameSize | 40 | StaticAnonymousTableOffset |
| 18 | SegmentTableOffset | 41 | StaticAnonymousNum |
| 19 | SegmentNum | 42 | InternalRelocTableOffset |
| 20 | ExportNamedTableOffset | 43 | InternalRelocNum |
| 21 | ExportNamedNum | 44 | StaticRelocTableOffset |
| 22 | ExportIndexedTableOffset | 45 | StaticRelocNum |

## 2. 表结构

| 结构 | 大小 | 字段 |
| --- | ---: | --- |
| SegmentEntry | 12 | `u32 offset, u32 size, u32 type`；type 0=text，1=rodata，2=data，3=bss |
| ExportNamedSymbol | 8 | `u32 name_offset`（绝对文件偏移），`u32 segment_tag` |
| ExportIndexedSymbol | 4 | `u32 segment_tag` |
| ExportTreeEntry | 8 | `u16 test_bit, u16 left, u16 right, u16 export_index` |
| ImportModuleEntry | 20 | `u32 name_offset`（绝对），`u32 indexed_off, u32 indexed_num, u32 anon_off, u32 anon_num` |
| ImportNamedSymbol | 8 | `u32 name_offset`（绝对），`u32 relocation_batch_offset` |
| ImportIndexedSymbol | 8 | `u32 index, u32 relocation_batch_offset` |
| ImportAnonymousSymbol | 8 | `u32 segment_tag, u32 relocation_batch_offset` |
| StaticAnonymousSymbol | 8 | `u32 segment_tag, u32 relocation_batch_offset` |
| RelocationEntry | 12 | `u32 target_tag, u8 type, u8 batch_end, u8 batch_resolved/symbol_segment, u8 pad, u32 addend` |

`SegmentTag`：低 4 位是段索引，`tag >> 4` 是段内偏移。字符串偏移在导出/导入模块表中是**绝对文件偏移**（已验证：`static.crs` 导出 0 的 name_offset = `0xE28` = ExportStringsOffset；导入模块 0 = `0xB62C` = ImportStringsOffset）。

一个 `.cro` 的段表 offset 是**文件偏移**（例如 `roEm001` text 在 `0x180`）；`static.crs` 的段表 offset 是**主程序虚拟地址**（text `0x100000`、rodata `0xBE6000`、data `0xD24000`），`static.crs` 文件本身只有 49,152 B 表数据。`static.crs` 的 data 段大小 733,508 = 265,184（data）+ 468,324（BSS），而头里的 `BssSize=32` 是该 CRO 自己的 BSS；主程序 BSS 精确边界见 P0 manifest（`0x00D64BE0..0x00DD7144`）。

## 3. 全量验证

| 检查 | 结果 |
| --- | ---: |
| 文件 | 110（109 `.cro` + `static.crs`），CRO0@0x80 与 FileSize 全部通过 |
| 109 CRO 匿名导入 | 31,732 |
| 109 CRO 外部／内部重定位 | 48,206／87,776 |
| 109 CRO 头 BssSize 合计 | 85,048 |
| 109 CRO 段合计 | text 6,528,300；rodata 439,540；data 396,328；bss 81,488 |
| 110 文件 CodeSize 合计 | 7,404,672 |
| `static.crs` 命名导出／匿名导入／外部重定位 | 198／1,719／1,763 |
| 全文件匿名导入（含 static） | 33,451 |
| 匿名导入落在目标模块段范围内／越界／缺模块 | 33,451／0／0 |
| 与目标模块命名导出的精确 tag 命中 | 0 |

**关于“0 个命名导出命中”**：`static.crs` 的 198 个命名导出是 C++ 运行时符号（如 `_ZN4__rw15__rw_facet_base...`），而 31,732 个匿名导入是**直接段+偏移地址**，不与这些名字对应。不能为了“匹配率”把匿名导入强行命名。

## 4. 引用图

- 110 个模块、234 条导入边。
- `static.crs` → 108 个模块（`roVillage` 207、`roTitle` 86、`roPlayerQuest00` 42、…）。
- 108 个 `.cro` → `|static|`；`roPlayerQuest05` 没有导入模块（0 个导入）。
- 18 条 CRO→CRO 边（`roOtomo`、`roEm008/076/084/087`），共 27 个匿名目标。
- `roEm001` → `|static|`：392 个匿名目标全部落在 static 段内（0 越界，0 命名导出精确命中）。

## 5. 候选函数（只报告，不声明可捕获 I/O）

| 来源 | 名称 | 段 | 偏移 | 提示 | 说明 |
| --- | --- | ---: | ---: | --- | --- |
| `roEm001` 命名导出 | `nnroControlObject_` | 0 text | `0x21B9C` | ARM | 文件 `0x21D1C`；`ldr r2,[pc,#0x80]; cmp r1,#5; push {r4,lr}; ldrlo pc,[pc,r1,lsl #2]`（switch 形状） |
| `roEm001` 匿名导入目标 | `<anonymous static target>` | 0 text | `0x9FC3B8` | ARM | static 代码镜像 `0x9FC3B8`；`push {r4,lr}; vmov r0,s1; mov ip,#0` |
| 同上 | 同上 | 0 text | `0xD6678` | ARM | `ldr r2,[r0,#0xf0]; cmp r2,#0` |
| 同上 | 同上 | 0 text | `0xD6698` | ARM | `ldr r0,[r0,#0xf8]; ldr r0,[r0,r1,lsl #2]; bx lr` |

同一地址的 Thumb 解码也在 JSON 中保留。当前没有运行轨迹，不能据此断言函数边界、调用约定或输入输出可捕获；下一步需要模拟器/参考执行记录来验证。

## 6. 未知

- `UnkSegmentTag`、`OnLoad/OnExit/OnUnresolved` 的实际语义与调用时机。
- ExportTree 的查找规则、StaticAnonymous/StaticRelocation 的真实用途（本样本为 0）。
- 重定位类型的完整集合与边界规则；本轮只统计，不写入。
- ARM/Thumb 真实状态；tag 的低位与 Thumb 位没有建立可靠关系。
- 模块装载顺序、auto-link 列表、实际驻留和卸载。

## 7. 复现

```bash
cd /root/MHGU-Vita
python3 tools/mhxx/cro_graph.py \
  --root references/repacks/3ds_pack/romfs/modules_MasterRelease \
  --out docs/evidence/cro-graph.json \
  --dot docs/evidence/cro-graph.dot
python3 tools/mhxx/selftest.py
```

参考：[Azahar `cro_helper.h`](https://raw.githubusercontent.com/azahar-emu/azahar/master/src/core/hle/service/ldr_ro/cro_helper.h)（字段与表布局，2026-10-27 查阅）。

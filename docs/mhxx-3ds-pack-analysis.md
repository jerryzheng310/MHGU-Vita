# MHXX 3DS 解包产物：历史输入简表

**定位**：本页只保留**历史 3DS 输入的身份与技术事实**。它**不是**当前移植基准的输入规格 —— 现在的代码基准是 `references/MHGURecomp`（Switch MHGU 1.4.0），见 [MHGURecomp 基准复用](mhgu-recomp-reuse.md)；用户现有的 3DS 输入**未更换、未删除**，仍在 `references/repacks/3ds_pack/`。旧页的 PSV 接入任务、P0 修复顺序、哈希重算与“建立 PC 运行基准”等证明型条目已删除，完整原文在当前 preimage 与 Git 历史。

样本：`references/Monster Hunter Double Cross cn v2.cia`（2,334,071,104 B）；Title ID `0004000000197100`／TMD version `0`；主内容 CXI `CTR-P-AGQJ`，程序名 `Rabbit_R`。`title_version=0` 与文件名里的 `cn v2` 都不能证明内部机器码、平衡参数或汉化等同某个未修改的官方版本。

## 1. 代码身份与装载布局（3DS）

| 项 | 值 |
| --- | --- |
| `decrypted/exefs/code` | 7,392,292 B，匹配 ExeFS 成员哈希；BLZ 展开为下面的解压码 |
| `decrypted/exefs/code.decompressed.bin` | 12,996,608 B，SHA-256 `961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018` |
| `decrypted/exheader.bin` ／ `static.crs` | 1,024 B ／ 49,152 B |
| text ／ rodata ／ data | `0x00100000` 11,425,536 B ／ `0x00BE6000` 1,302,300 B ／ `0x00D24000` 265,184 B |
| BSS | `0x00D64BE0`–`0x00DD7144`，468,324 B（起点等于 data 精确末尾；栈另计 65,536 B，不重复计入镜像） |
| 跨度 | text 起点到 BSS 尾 13,463,876 B ≈ 12.84 MiB，不含堆、线程栈、图形内存与动态模块驻留 |
| ISA | 3DS 为 ARM11 ARMv6K、ARM／传统 Thumb、VFPv2；PSV 为 Cortex-A9／ARMv7-A |
| exheader 声明 | 33 个依赖模块与 33 个非空服务名（32 标准槽＋1 扩展槽），候选 `fs:USER`、`gsp::Gpu`、`hid:USER`、`dsp::DSP`、`ldr:ro`；属许可／依赖声明，不等同实际调用清单 |

已知容器缺陷（原件保留、未修）：`contents/content0.cxi` 比声明多拼 2,187,264 B（正好是说明书长度）；合成 `decrypted/exefs.bin` 比声明大 16 B 且 512 B 文件系统头实际位于 7,650,832。独立成员 `code`／`banner`／`icon` 与解压码哈希均通过，故静态研究可直接使用独立文件。

## 2. 模块与资源（属于 3DS 样本，不属于 Switch 样本）

- RomFS：**13,762 文件／1,608 目录，2,301,600,166 B**。顶层分布：arc 12,251（1,441,884,724 B）、sound 555、movie 10、modules_MasterRelease 110、table 802、system 31、`.crr` 1、根文件 2。设备侧资源根为 `ux0:/data/mhxx/data`。
- CRO：`romfs/modules_MasterRelease/` 的 **109 个 `.cro` ＋ 1 个 `static.crs`** 全部在偏移 `0x80` 出现 `CRO0`，声明长度一致；110 个头部 `CodeSize` 合计 7,404,672 B，109 个 CRO 段表另有 text 6,528,300／rodata 439,540／data 396,328／BSS 81,488 B（与头部 `BssSize` 合计 85,048 B 不等，须在加载器语义里解释）。文件名分布 87 `roEm*`、16 `roPlayerQuest*`，另有 `roTitle`／`roVillage` 等；职责与加载时机未证。
- ARC：全树 **12,255 个 ARC** 只读解析，魔数 `ARC\0`、版本十进制 17（`0x11`），12 B 头＋80 B 成员记录，211,943 成员／271 类型哈希，未发现表或成员越界。其表项结构与 Switch 样本相同，有助于复用容器层代码；**不代表** TEX／MOD／MRL／LMT 字段语义一致或资源可直接互换。
- 旧静态统计（25,743 候选入口、931,640 候选指令、32.43%）因脚本边界／条件码缺陷**不再当覆盖率或函数总数引用**；完整 IVFC 校验、全部资源内容完整性、真实动态覆盖亦未做。

## 3. 证据入口（只读，本轮未执行解密或游戏）

[只读复审报告](evidence/reaudit-2026-10-26.json) 与[脚本](evidence/reaudit-2026-10-26.py) · [ARC 全目录报告](evidence/review-3ds-arc.json) 与[脚本](evidence/review-3ds-arc.py) · [RomFS 索引校验](evidence/romfs-index-test.txt) · [Switch 样本对照](evidence/unpacked-analysis.json) · 原提取产物目录 [`references/repacks/3ds_pack/`](../references/repacks/3ds_pack/)。本页的静态结论不证明游戏可运行，也不构成任何移植验收。

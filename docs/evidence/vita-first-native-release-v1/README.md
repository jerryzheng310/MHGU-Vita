# 首版准备：实际构建、离线媒体与直接文件适配

**当前不是可交付首版。** 没有原版 CG／菜单的 PSV 功能验收，没有完整游戏资源 ZIP。
本页只索引实际结果；目标仍是一次正常节点：原版 CG 音画 → 可操作原版菜单（BGM／音效）。

## 已完成的工程范围

| 项 | 真实结果／入口 |
| --- | --- |
| 生产入口监管 | 默认 production 调用 `rt_boot_start`，监管 main_finished／BUSY／RELEASED／owner／NPDM；launch OK 不表示 UI ready。`entry-call-diagnosis-v1` 首断言未识别 ARM/Thumb veneer 而失败，`build-and-census-review-v2` 追真实 veneer 才核实调用，不改判旧检查 |
| 全输入清点 | `full-inventory-v1`：14,511 ARC／258,272 members／21,020 loose／35,531 files，266 type hashes／238 未识别；有界前缀清点，不是完整解压 CRC 或转换完成 |
| 原版影片 | `movies-remaining-bake-v4`：全 10 段 native bake，保留原片 provenance。需要兼容编码的影片真正编码 High3.2，视频有损；音频逐包原 bytes／SHA 与时序核对 |
| 影片直接文件 store | `movies-stores-pack-v1`：新 `build/vita-first-native-release-v1/movies-stores-v1/`；`movie-stores-inspect-v2/summary.json` 独立核对全部 32,915 视频 AU＋51,490 音频包的所有 record 字段、payload／index SHA 与原片 end |
| 原生读取／Extractor | `movie_store.[ch]`＋`movie.c` 真实文件／16 槽接口／样本／元数据已接；raw AAC range 不含 header，Read 不推进、短读不成功，失败 close 保 owner。AAC polling Decoder 另已接；视频／音频输出／GXM 未接；无实机执行 |
| 电影 ABI 修正 | `movie-hle-abi-diff-v1`：FindInt64 `Px` 写 8 B；FindRect 后两个输出来自栈，不把 r4/r5 内容当输出地址；v134 SDK 归档／双链接通过 |
| 直接文件挂载 | `fs_mount.c` 保留原 MountRom／Query ABI，真实 SDK MountHost 构建 mount/accessors；fsp cmd17 → 只读 HostFs，实际目录 `ux0:/data/mhxx/data/native/cpu`。不是 RomFS image；IStorage 200／202／203 仍拒绝 |
| 原生媒体目录树 | `media-catalog-build-v1`／`media-catalog-inspect-v1`：10 片、30 文件／1,116,441,533 B，catalog 1,616 B；全部目录键／原生文件 SHA 独立核对；不是完整游戏资源 ZIP |
| AAC SDK 组件 | `native_aac.[ch]` 调真实 SceAudiodec AAC-LC 单帧 API；完整原 ADTS reader、256B 对齐与失败 owner 保留。v144 已接 Decoder HLE polling 子集，仍无音频输出／硬件执行 |
| AAC Decoder HLE | 真实 19 槽／guest input＋PCM 缓冲／raw AAC 标准 ADTS transport 封装／有限 polling pool；明确未实现视频、flags2/4、EOS、async 通知及完整 SDK 边缘语义 |
| SDK 当前验证 | `native-decoder-aac-archive-v2`、`native-decoder-aac-production-link-v1`、`native-decoder-aac-diagnostic-link-v1`：v144，418 对象、零编译／入口警告、双链接 rc0；`native-decoder-aac-final-review-v1` 核最终 SHA、19 个槽与独立复核 OK。未进行 PSV 功能验收 |
| 视频 SPS 事实 | `movie-avc-sps-v1/summary.json` 扫全部 32,915 AU，每片唯一 SPS；coded960×544／visible960×540、max ref4／reorder2，最大 AU379,810B；不是硬件 API／EOS 证明 |

v136 production ELF：159,948,076 B，SHA-256
`e1637d2fac79570b677392690a462ba4691a073751f57497b266b7c2e752b8ca`。

v136 diagnostic ELF：19,562,188 B，SHA-256
`25cfc5422c02553817cd94ead0b0cdd0c74c235ddc628aa1e7617fd1cf774677`，
与 v131 已核诊断 ELF 字节相同；未修改 v64 场景／shader／纹理／uniform 契约。
v137 production ELF：159,948,824 B，SHA-256
`0dd0edfb9267aae37c81c848a20a7715bc3ffb5073d532fa17bd5540760e4cf6`。
v140 production ELF：159,954,076 B，SHA-256
`11d9d4e1e213f58a2f48d70bc609bd12a58e7bbe6794fcb529a9e2f54a385d1c`。
v142 production ELF：159,956,892 B，SHA-256
`433575fa060c294a6766a7a4fcaca1918d1c94abdc0d4ef4dda2c8572c64d522`。
v144 production ELF：159,963,344 B，SHA-256
`0115fa3ea8cb8270b0c83a07d8f4902d2c8dfa78284cf7a98c65c35919824628`。
v144 diagnostic 与上述 v131／v136／v137／v140／v142 字节相同；没有新 SELF／VPK。已有 v133 `MHGU-AOT-Build0001-NOT-READY.vpk` 仅保留集成产物，不建议安装。
ELF LOAD 大小不是 PSV RAM／装载成功证据。

## 文件适配的协议依据与纠正

- `sdk-direct-mount-exports-v1`／`sdk-hostfs-method-word-v1`：实际 SDK BuildID `cb8e7f9a…`，
  vtable word `0x5b9e0` 加 SDK base 得 `f_245b9e0`，追原生成 C 确认 OpenHostFileSystem cmd17。
- 输入是 X[0]、固定 `0x301` B UTF-8 FspPath，无 InRaw flags；返回一个真实 IFileSystem outobject。
  只允许配置 root，拒绝其他路径，保留 SDK FileHandle／save／SD 语义，不将 Vita UID 当 guest handle。
- 本地 `IpcReq.data_size` 可能包括 SDK CMIF 尾部余量，不能由“无 InRaw”推出 0；独立审查找出同形 16 B 反例后，
  `direct-fs-wire-before-v1` fresh GO 去掉错误 zero-tail gate，按既有无参 handler 语义，不猜一个新 padding 长度。
- Query 的真实 cache 是对齐的路径 descriptor＋UTF-8 root，Mount 转调 SDK 原函数并完整恢复 Cpu、只留 r0 Result。
  root 必须已存在；不 mkdir 空 assets 树假 ready。原 ARC-entry／native TEX resource seam 仍未接，文件层成功不等于游戏资源可用。

## 原始失败不改判

- archive132 仍是用户中断、无终态 rc 的[旧 RomFS 候选](../vita-production-romfs-v1/README.md)，没有重试／补结果；133–136 为独立授权的新盘面构建。
- movie01 的 unsupported level、错误 ffprobe argv、discard packet gate 均保留；源 encoded／presented 数不同，改为精确呈现集合比较，不用一帧容差。
- movie02 中间 MP4 format duration 与原片不同，见 `movie-container-clock-note.md`；原 clipEnd 保持权威，音频／呈现精确检查不放宽。
- movie07 首先因色彩 range 丢失失败，显式保存后又被 PTS gate 拦下；`movie07-pts-diagnosis-v1` 确认 encoder 默认时基量化，显式 source encoder timebase 后 `movie07-compat-prepare-v2` 才通过。
- `movie00-store-pack-v1/v2` 分别因错误 consumer status capability 要求、ASC 重复减1失败。后续三份工具 rc0 store 又被独立全字段检查发现完整 ADTS 范围错误，**拒收**；原 status／payload 不改写。
  修复只序列化已验证 raw range，新 `movies-stores-v1` 才通过 `movie-stores-inspect-v2`，不改 expected 掩盖差异。
- `store-schema-before-v1` 的后段父 AST 检查引用旧 helper 名而失败；新的只读 `clock-partial-review-v1` 比较全部 helper，不补写 partial，不改失败。
- 两次 edit partial 都停止：clock 的冗余 nested 标记未应用后由父核对当前盘面接受；gen list 缺项有 fresh snapshot 与显式 GO 才补。没有自动重试／回滚。
- `milestone-source-review-v1` 的 diff-check rc2 是 rt.h 既有 CRLF 风格；v2 核实前后全 CRLF，按 CRLF-aware 精确范围检查通过，没有格式化或静默清理。
- Python PRIMARY Pyright 的 `sys.stderr` 属性错误仍保留（prepare 5／store 9）；CPython 执行成功不是 LSP 全净。既往子代理越界 helper／pyc 操作的原记录不删除，不扩大为正式父验收。

## 下一步与验收边界

Extractor 与 AAC polling Decoder 已接真实 native 数据／SDK 路径；继续接视频 codec、完整 Decoder 边缘语义与音频／GXM／同步／原片 EOS；补 ARC direct-entry／native TEX factory 与其余 converter。
初版 v138 编译 rc0 但独立 review BLOCK（Seek 无法从耗尽／错误恢复），原报告已逐字捕获在 `native-extractor-review-capture-v1`。
修复使用真实 last PTS／明确恢复策略，补 Buffer 逻辑边界与原 D0 `_ZdlPv`；独立复核解除原 BLOCK，父另核最终 invalidCtor owner。
v139 编译与最终 v140 编译／链接分别保留，不覆盖 v138。最后微调子代理越界执行一次只读 git status 的事实亦保留在 final receipt，不改判为合规。
`1018805`／v140 后另发现五个状态宏误写为十进制，已另提交修为原始十六进制并加 C11 wire 断言；旧结果不能证明原值正确。
辅助规则对 `_Static_assert` 的六条保留名发现保留、不 suppress，实际 C11 SDK 编译通过；早先批量 LSP 的单路径 timeout 也未改称 clean。
详见[状态值与 Decoder 栈参数纠正](movie-wire-status-correction.md)。
Decoder 首轮 `07c5b297…` 的自锁与 guest owner 丢失保留实际快照；`027f943e…` 修复后 v143 编译 rc0，但独立 ABI review 仍 BLOCK，未据此链接或验收。
`0666cf9f…` 修正状态码／missing-impl 次序／PCM 错带 ASC 后，v144 双链接与最终复核 OK；原 BLOCK 见 `native-decoder-aac-abi-before-v3/independent-BLOCK.md`。
当前 19 个 C11 keyword 的辅助保留名发现也保留，不 suppress、不改判为所有 lint clean；功能依然未验。
现已查的 ARC entry read 均无条件 zlib，不能改 entry flags 冒充 raw；238 类未识别资源不计转换。
任何缺口都不能由假对象／假成功／白纹理／自制菜单代替。功能只由用户在实体 PSV 正常节点验收。

原始 `movie::` ABI／资源管理器地址纠错见[原始接口核对](original-api-corrections.md)；只读证据不等于端上流程已接。

活动状态：[状态](../../status.md) · [计划](../../plan.md) · [媒体契约](../../native-media.md)。

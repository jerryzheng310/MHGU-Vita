# 主线续接：从已验收 CG 后端回到原游戏

## 当前停点

独立 movie05 CG 音画播放已获用户确认，技术基线见 [原片 CG 播放](native-movie-playback.md)。v151 已把原 AVC `(1,4,1)` flags0 的 data HLE／真实 NV12 输出编入生产，尚未实机；下一接缝是 EOS、真实通知、GXM 呈现与音频消费者。Scene64 原龙／地图／天空仍是已验收图形基线。

主线仍使用 `references/MHGURecomp` 的静态 AOT、Switch 语义、直接转换文件与原生 GXM。不恢复 RomFS，不把独立播放器或自制菜单当作原游戏流程。

## 已落地：native AVC v151 与真实 NV12

`src/platform/vita/native_avc.c/h` 保留默认 RGBA open，新增 `open_nv12`：按公开 client 对应的 `PACKED_RASTER20`，实际 coded 960×544、used 783360，Y@0、UV offset 522240、stride 960，visible 960×540 来自 crop。`src/platform/vita/movie_video.c/h` 读取可信目录的 `clip.idx` source metadata 表，按 signed PTS 排序并保留负 PTS／DISCARD／clipEnd；AU 仅由 caller 送；tag=rank+1 匹配历史 accepted 集合、不比当前 Send；4 个真实 native lease 保持排序／queued／external／quarantine；source start 仅 rank0；MV 已有显式 end_input／drain，尚未连 guest EOS。

编译与链接见 [v151 构建检查](evidence/vita-mainline-movie-v1/movie-video-build-inspect-v151/summary.json)：archive `switch-1.4-v151` 420 对象、全部 compilerRc0、零编译警告，gamelib `7a0d2ff5f685605a` 与 `--original-instructions` 不变；生产 ELF `production-native-v151/mhgugame-native.elf` 159,970,516 B、SHA-256 `3c531aac…`，诊断 ELF `diagnostic-scene-v151/mhgugame-native.elf` 19,562,512 B、SHA-256 `88849ce6…`（与 v150 逐字节同）。6 个 native API＋8 个 MV API 只进生产 ELF，诊断未拉入，strong undefined 0，ABI elf32／v7／vfp 各 420；Scene64、shader／renderer／包／旧 CG 与 resources／用户 WIP SHA 不变，无新 VPK、无 device run。6 个改动路径 activeLSP 无 primary，16 条 aux malloc ownership 提示保留未 suppress。HLE 43/44 实际现场保存后按 fresh GO 补 3 个 init，未回滚／重放；原失败记录保留，parseclean 不算编译。

## 原调用点已证：AVC=(1,4,1)，AAC=(4,1,1)

原 Decoder factory 调用点已用正式静态命令复核闭合（非子任务抽检），依据 [factory 数据](evidence/vita-mainline-movie-v1/original-decoder-factory-data-v1/index.json)：MIME 表 `video/avc`→type1、`audio/mp4a-latm`→type4；`video/` 前缀调用 format4，`audio/` 调用 format1；`original-decoder-factory-v2/main-13c0190-13c03b0.asm`、`original-decoder-wrapper-callers-v1/main-13c0a2c.asm`、`main-13c1c78.asm` 与 `original-decoder-callers-v1/main-13c2a08.asm` 均落到 mode1。故本游戏 AVC=(1,4,1)，对原 mode1 实现 polling 方法子集；AAC=(4,1,1)。原 subsdk0 format2 另有 ARGB 分支（不能否认其存在），但本 factory 未选它。

[原视频 ABI v2](evidence/vita-mainline-movie-v1/original-video-abi-v2/index.json) 与 `fn-3445b0.asm` 证明每帧从 24 B records 写出 8 个键：`width`、`height`、`crop-width`、`crop-height`、`nv12-y-stride`、`nv12-uv-stride`、`nv12-y-offset`=0、`nv12-uv-offset`=height×stride。这些只证明静态契约，不能据此声称 PC runtime 自填的 color-format=21 就是原 SDK 值；EOS／flags／Buffer lifecycle 仍要按原调用方接线。

## 已落地：guest Decoder 原 AVC flags0

`src/aot/hle/movie.c` 已不只 AAC：原 AVC `(1,4,1)` flags0 实际走 Configure→Start→Send 真实 guest AU→MV submit→Acquire 4 个逻辑槽（非 native slot）→GetOutputBuffer 两段 bulk copy 裁成 tight NV12（777600；Y 0、UV 518400）→显式 Release；允许未 Get 直接 Release。native 帧持到 Release，native hostptr／UID 绝不写 guest。

- 源身份由 catalog `directory[1024]` 按值从 Extractor 快照到 encoded Media；MV 独立 store／ownership，无共享 timeline 引用图。
- 输出 Data 必须 caller `Buffer.data`(+0x20) 预提供，容量够且 span 合法；own0/1 都允许，成功仅写 offset0／size，不覆盖 data／cap／own，不偷换 borrow 输出。
- decoded NV12 MIME 独立 `video/raw`（0x130）；encoded 仍 `video/avc`；8 keys 规范化真实数据；slot 17 格式成功才 GetBuf。PCM decode 算法／样本未改，GetOutputBuffer 目的地语义按原库 copy 修正；GetOutputBufferSize 对 audio 8192／channel-count<<12、video 777600，second 值 1 不宣称 buffer-count。
- 非 NULL RegisterEvents 只到 STATE，未实现通知不假 OK；NULL 清除允许。AAC Flush 在 SDK reset 前把 held output 置 STATE，空输出仍真实 reset；video Flush 置 STATE。既有 19 槽 AAPCS、guest span 校验、真实 `_Znwj/_ZdlPv`、Buffer 字段与 pending-owner 清理继续复用；源序队列已由 MovieVideo 保持；实际 GXM 显示提交与 AudioOut 仍需另接，不把独立播放器线程当 guest API。

限制：HLE 仍 flags0／startup rank0 only；flags2/4、EOS、seek、非 NULL events／async 通知、原 game GXM 消费者、AudioOut 服务、BGM 菜单资源未接。NV12 与新 HLE 均无本项目实机验收；公开 FFmpeg client 布局是实现依据，非 hardware 证明。

## 下一项：EOS 原 caller flag 证明与真实消费者接缝

先证明原 caller 的 EOS／flag 语义并接 guest EOS（MV 显式 end_input／drain 尚未连 guest EOS）；再补真实通知、GXM 呈现与 AudioOut 音频消费者接缝，沿原 game 路径走，不另起播放器协议。目标下一正常实机仍为原版开场 CG→可操作原版菜单（含音效），不发新 probe。

## 正常交付节点

原版开场 CG → 原版可操作菜单（BGM／按键音效），然后选档 → 建角 → 进村。独立单片验收不把这五项自动标记完成；本轮不加新 probe 包，下一正常实机节点不变。

运行日志每次启动先删除上次文件，再新建本次日志；一次启动只初始化一次，不能每行重复删除。当前修正覆盖 CG 参考入口与 AOT／trace，宿主构建记录保持独立运行目录。

本轮旧 AVC 包／中间产物／审查日志在结论提交后按父会话精确清单清理；保留当前可用包、纯资源、最小验收原始日志与摘要、公开 ABI 依据、Scene64、用户原件和现存 WIP。历史只在工作树退出，不改写 Git。

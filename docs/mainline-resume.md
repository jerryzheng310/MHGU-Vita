# 主线续接：从已验收 CG 后端回到原游戏

## 当前停点

独立 movie05 CG 音画播放已获用户确认，技术基线见 [原片 CG 播放](native-movie-playback.md)。本轮 AVC 专项结束，不再逐函数发探针；Scene64 原龙／地图／天空仍是已验收图形基线。

主线仍使用 `references/MHGURecomp` 的静态 AOT、Switch 语义、直接转换文件与原生 GXM。不恢复 RomFS，不把独立播放器或自制菜单当作原游戏流程。

## 已落地：native AVC v150 硬件叶子

`src/platform/vita/native_avc.c/h` 新增真实 SDK 硬件解码叶子：固定 RGBA8888、coded 960×544、visible 960×540、参考帧 4、单流；4 个物理输出槽，所有 Decode 与 Stop 路径 cap1；输出 tag 保持 opaque 原始值；帧 lease 为 process-lifetime uint64、不 wrap，uid 0 有效。Delete／Term／Free 失败保留真实 ctx；open 失败 unlock 已修，owner 不被覆盖，旧 token 跨 open 已独立复核。该叶子不含 GXM／Guest／CPU CSC／文件日志／排序／ABC；它只是 native 叶子，不等于已抽全部四槽显示排序队列，也不等于已接 guest 视频。

编译与链接见 [v150 构建检查](evidence/vita-mainline-movie-v1/native-avc-build-inspect-v1/summary.json)：archive `switch-1.4-v150` 419 对象、0 编译警告，gamelib `7a0d2ff5f685605a` 与 `--original-instructions` 均不变；生产 ELF `production-native-v150/mhgugame-native.elf` 159,967,232 B、SHA-256 `38e9fabf…`，诊断 ELF `diagnostic-scene-v150/mhgugame-native.elf` 19,562,512 B、SHA-256 `88849ce6…`（与 v149 逐字节同）。新 provider 5 个 API 只进入生产 ELF，诊断未拉入，strong undefined 为 0。Scene64／原 CG 包及资源 SHA 不变，无新 VPK、无 device 执行；`src/aot/hle/movie.c` 保持 AAC-only 并拒 video。

## 原调用点已证：AVC=(1,4,1)，AAC=(4,1,1)

原 Decoder factory 调用点已用正式静态命令复核闭合（非子任务抽检），依据 [factory 数据](evidence/vita-mainline-movie-v1/original-decoder-factory-data-v1/index.json)：MIME 表 `video/avc`→type1、`audio/mp4a-latm`→type4；`video/` 前缀调用 format4，`audio/` 调用 format1；`original-decoder-factory-v2/main-13c0190-13c03b0.asm`、`original-decoder-wrapper-callers-v1/main-13c0a2c.asm`、`main-13c1c78.asm` 与 `original-decoder-callers-v1/main-13c2a08.asm` 均落到 mode1。故本游戏 AVC=(1,4,1)，即 tight NV12 polling；AAC=(4,1,1)。原 subsdk0 format2 另有 ARGB 分支（不能否认其存在），但本 factory 未选它。

[原视频 ABI v2](evidence/vita-mainline-movie-v1/original-video-abi-v2/index.json) 与 `fn-3445b0.asm` 证明每帧从 24 B records 写出 8 个键：`width`、`height`、`crop-width`、`crop-height`、`nv12-y-stride`、`nv12-uv-stride`、`nv12-y-offset`=0、`nv12-uv-offset`=height×stride。这些只证明静态契约，不能据此声称 PC runtime 自填的 color-format=21 就是原 SDK 值；EOS／flags／Buffer lifecycle 仍要按原调用方接线。

## 下一项：native NV12 输出与 guest Buffer 接缝

`src/aot/hle/movie.c` 当前仍只有 AAC polling 子集：

- Configure 对 `media->video` 返回不支持；仅音频配置会打开 `NativeAac`。
- Start／Send／AcquireOutput／GetOutputBuffer 只维护 AAC 输入与 guest PCM 输出；Send 仍只接受 flags=0。
- 输出格式当前为 PCM，没有真实视频输出 metadata／lease／EOS 接缝。

下一项先做真实 native NV12 输出，不再泛查 ABI：公开客户端 wiliwili 的固定 `PACKED_RASTER` 映射可作实现依据，但它不是本项目硬件验收。输出必须来自真实 NV12 布局，不能把 native RGBA 指针伪装成 NV12，也不能把 native 地址或 Vita UID 写进 guest Buffer。随后接原 19 槽 Buffer 元数据（上述 8 键、每帧更新）、guest 内存真实拷贝或合法 alias＋租约，再补 EOS；之后沿原 game 呈现与音频路径走，不另起播放器协议。

可复用既有 19 槽 AAPCS、guest span 校验、真实 `_Znwj/_ZdlPv`、Buffer 字段和 pending-owner 清理。原生侧复用 v150 已编入的容量／句柄与 4 个物理输出槽，显示排序队列与 GXM 呈现仍需另接，不带 ABC／CONTENT 长测量入口，也不把 RGBA 输出当 NV12；音频复用 native AAC 与真实输出机能，但必须按游戏实际音频协议接线，不直接把独立播放器自开 store 的线程当 guest API。

## 正常交付节点

原版开场 CG → 原版可操作菜单（BGM／按键音效），然后选档 → 建角 → 进村。独立单片验收不把这五项自动标记完成；本轮不加新 probe 包，下一正常实机节点不变。

运行日志每次启动先删除上次文件，再新建本次日志；一次启动只初始化一次，不能每行重复删除。当前修正覆盖 CG 参考入口与 AOT／trace，宿主构建记录保持独立运行目录。

本轮旧 AVC 包／中间产物／审查日志在结论提交后按父会话精确清单清理；保留当前可用包、纯资源、最小验收原始日志与摘要、公开 ABI 依据、Scene64、用户原件和现存 WIP。历史只在工作树退出，不改写 Git。

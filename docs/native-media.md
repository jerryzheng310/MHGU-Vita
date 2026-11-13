# 原版影片：离线准备与端上读取

当前完成的是**原生压缩流＋时间索引＋真实 SceIo 文件读取组件**，不是 CG 播放。
Extractor／Decoder、硬件解码、PCM 音频输出、GXM 呈现、同步与末帧／EOS 调度尚未连接。
不以 AvPlayer 空壳、假 sample 或返回成功的 stub 代替这些接口。

## 已核实产物

全输入清点中的 `nativeNX/movie/movie00.mp4`–`movie09.mp4` 共 10 段均完成：
32,915 个视频 AU、51,490 个音频包。实际批次：

- `build/vita-first-native-release-v1/movies-native-set-v4/status.json`：全部 native bake 路径与原片 provenance。
- `build/vita-first-native-release-v1/movies-stores-v1/`：每片 `clip.idx`、`video.h264`、`audio.aac`、provenance／status。
- `docs/evidence/vita-first-native-release-v1/movie-stores-inspect-v2/summary.json`：独立检查全部 84,405 records 的每一字段、完整 payload SHA、索引 SHA／边界与原片 clipEnd。

这些不是完整游戏资源 ZIP，也未宣称硬件解码／CG／菜单通过。
已另生成 `build/vita-first-native-release-v1/native-media-tree-v1/`：`catalog.bin` 与 10 个完整原生片目录，
30 个 native 文件共 1,116,441,533 B；不是完整游戏资源包。C 目录查询已实现，原游戏 Extractor 尚未调用。

## 三步离线管线

输出目录必须不存在；失败保留 `.partial` 与原始命令／探测结果，不自动重试或覆盖。
原版输入始终只读。

```sh
# 超过当前支持 profile/level 的原片：真正编码 High 3.2，不只改 level 标签
python3 -B tools/mhxx/vita_movie_prepare.py --input SOURCE.mp4 --out NEW_COMPAT

# 已兼容原片，或上一步生成的 prepared.mp4
python3 -B tools/mhxx/vita_movie.py --input SUPPORTED.mp4 --out NEW_BAKE

python3 -B tools/mhxx/vita_movie_store.py --clip NEW_BAKE \
  --resource-key nativeNX/movie/movie01.mp4 --prepare NEW_COMPAT --out NEW_STORE
# 未经 compatibility encode 的直接 bake 不传 --prepare
```

- 原生流限已核 H.264、yuv420p、尺寸不大于 960×544、level≤3.2，以及 AAC-LC／48 kHz／双声道；不默默转换未知 codec。
- compatibility encode 使用 libx264 slow／CRF16／ref4／VBV16 Mbit，**视频有损**；尺寸／SAR／呈现帧／时间严格核对，音频 stream-copy 并逐 packet 比较原始 bytes／SHA／时间。
- 源 D（discard）packet 保留为编码 provenance，不作为呈现帧；prepared 不得含 D／corrupt packet。比较完整呈现 PTS 多重集，不接受“少一帧”或时间 epsilon。
- 显式传源 encoder timebase，避免帧率网格量化源 PTS；复制已知色彩 metadata 并写 colr，不能把缺失 range 当成 tv。
- 原片 container／audio 决定 clipEnd；prepared MP4 只是宿主中间文件，其舍入时长单独记录，不覆盖原片 end。末帧保持／结束裁剪尚需 runtime 实现。
- bake JSONL 保留源整数 ticks 与时基；`clip.idx` 使用既定整数微秒 PTS／DTS／duration，不将原时间改写为固定帧率。

## 原生媒体目录绑定

```sh
python3 -B tools/mhxx/vita_media_catalog.py --stores SUCCESS_STORE_SET --out NEW_MEDIA_TREE
```

只复制每片三个 native 文件，流式写入／回读 SHA，不复制 MP4／原版 romfs／开发机中间物。
`catalog.bin` 为 MVMC v1：16 B header＋160 B record，record 为 `key[64]`／`dir[96]`，NUL 后全零。
key 严格升序、唯一；dir=`clips/`＋完整 resource-key SHA-256，无绝对路径或截断 hash；支持 1–4096 条。
本轮 catalog 1,616 B，SHA-256 `2eea8d31aa870b10ffed0329fca7b5619abfbdb2f0504b7099c11c2e2fd28f9a`；
`media-catalog-inspect-v1` 独立核对所有目录／30 文件长度与 SHA，不只核 metadata。

`movie_catalog.[ch]` 真实 SceIo 读取并校验全部表，`open/lookup/close`；lookup 接受 canonical key、`app:/` 或单前导 `/`，
不猜别的 namespace，不允许跨目录；未命中与非法格式区分。UID0／短读／close 失败 owner 均明确处理。
调用方提供 media root；未来发布子树定位 `ux0:/data/mhxx/data/native/media`，不同于文件挂载根 `native/cpu`。
目录查询成功不表示 payload 已打开，更不表示可播放；未将 root 或硬编码十片映射写进 catalog。

## 直接文件二进制契约

`clip.idx` 为小端 version 1：96 B header，64 B record。
header 保存尺寸、48 kHz／双声道、两轨数量、原片 clipDuration、native 文件长度、两轨索引偏移与实际 AAC ASC。

- video record：完整 Annex-B AU 的 offset／size。
- audio record：`audio.aac` 中 **raw AAC payload** 的 offset／size，**不含 ADTS header**；文件本身仍保留完整 ADTS。
- 两轨都保存有符号 PTS／DTS、duration、key／discard flags、source position；音频另有 skipSamples／discardPadding。
- ASC bytes `11 90`，小端整数值 `0x9011`（不是 `0x1190`）；无可猜的 SDK decoder configData。

`src/platform/vita/movie_store.[ch]` 真实 `sceIoGetstat/Open/Pread/Close`，校验 header／全部 records／音频前置 ADTS、边界与文件长度。
接口 `open/info/get_packet/read_packet/close` 只读压缩数据，不解析 MP4／RomFS，不创建 SDK／guest 句柄。
UID 0 有效；短读返回实际部分长度且不报完整成功；失败 close 保留对象和失败 FD，不能丢失所有权。
调用者须串行，不可并发 close/read。

组件已编入 v137 的 417 对象严格归档并完成双模式链接；`media-component-link-scope-v1` 已核最终生产 ELF
确实保留 `movie_catalog_open/lookup`、`movie_store_open/read_packet` 定义，不仅是未使用归档对象。
**未在 PSV 执行该读取组件或解码**。
公开 SDK 缺少部分解码时间戳／缓冲／结束语义的证据，不能借组件编译通过虚称播放已接。

## 保留的失败与纠正

原命令错误、movie01 的 discard-frame gate、movie02 中间容器时钟、movie07 色彩遗漏／encoder 时基量化均保留原始失败。
首批 store 的 status capability 消费与 ASC 算术问题已修；更后面的独立检查发现 audio record 错写完整 ADTS 范围，
旧 `movie00-store-v3`、`movie01-store-v1`、`movie02-store-v1` 虽工具 rc0，**被父拒收为 native-compatible 产物**，原文件不改写。
修复只把已验证的 raw range 写进索引；新 `movies-stores-v1` 才通过全字段检查，没有把 expected 改成错误格式。

完整运行与 SDK 证据入口：[首版准备记录](evidence/vita-first-native-release-v1/README.md)。

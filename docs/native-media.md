# 原版影片：离线准备与端上读取

已完成原生压缩流／时间索引／真实文件读取，以及原 Extractor／AAC／AVC data HLE；v153 新接显式 flags4 EOS 与四个真实 guest EventType 通知。
**独立 v16 播放器已在 PSV 播放实际 movie05，用户确认 CG 音画符合预期**：1535 帧完整呈现、2403 音频块完成排空；该验收只覆盖独立播放器，不等于新 HLE／NV12 已实机。
主线游戏的 Decoder 视频分支已接真实 NV12（未实机）；原版开场 CG→菜单、菜单 BGM／音效、其它音频协议及原流程仍未闭合、未实机。audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查，见[消费源提交](evidence/vita-original-consumers-v1/consumer-source-commits-v154-v2/summary.json)；不以独立包替代原游戏流程验收。
关键修复、真实帧队列和主线复用约束见 [CG 播放技术基线](native-movie-playback.md)，下一接缝见 [主线续接](mainline-resume.md)。v181 源码提交 `72c8fe0…` 的 Window／Present 源码检查点（425 对象、0 warning、双链接、strong undefined 0）仅为源／交叉编译检查，不表示原版开场 CG、菜单或 movie／GUI 已接通或已实机；独立 v16 与 Scene64 各保留原验收，不替代 OriginalGame，整体仍 0/5。见[源码检查点](evidence/vita-original-consumers-v1/ngr-window-present-build-inspect-v181/summary.json)。

## 已核实产物

全输入清点中的 `nativeNX/movie/movie00.mp4`–`movie09.mp4` 共 10 段均完成：
32,915 个视频 AU、51,490 个音频包。实际批次：

- `build/vita-first-native-release-v1/movies-native-set-v4/status.json`：全部 native bake 路径与原片 provenance。
- `build/vita-first-native-release-v1/movies-stores-v1/`：每片 `clip.idx`、`video.h264`、`audio.aac`、provenance／status。
- `docs/evidence/vita-first-native-release-v1/movie-stores-inspect-v2/summary.json`：独立检查全部 84,405 records 的每一字段、完整 payload SHA、索引 SHA／边界与原片 clipEnd。

这些不是完整游戏资源 ZIP；movie05 独立 CG 已验收，不代表全部十片或原菜单通过。
已另生成 `build/vita-first-native-release-v1/native-media-tree-v1/`：`catalog.bin` 与 10 个完整原生片目录，
30 个 native 文件共 1,116,441,533 B；不是完整游戏资源包。catalog／store 已用于独立实机播放，guest Extractor 调用路径仍未整体验收。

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

### 从原片重建单片 `movie00`

在仓库根目录运行。`R` 是 `build/` 下尚不存在的本次目录，不把输出指向原件或 `references/`，失败保留且不覆盖。
`movie00` 原片满足当前离线限制，不经 compatibility encode。

```sh
set -e
R=build/movie00-rebuild
mkdir "$R"
python3 -B tools/mhxx/evidence_run.py --out "$R/bake-evidence" -- \
  python3 -B tools/mhxx/vita_movie.py \
  --input references/repacks/switch_pack/updated/romfs/nativeNX/movie/movie00.mp4 \
  --out "$R/bake"
python3 -B tools/mhxx/evidence_run.py --out "$R/store-evidence" -- \
  python3 -B tools/mhxx/vita_movie_store_set.py --clip "$R/bake" \
  --resource-key nativeNX/movie/movie00.mp4 --out "$R/stores"
python3 -B tools/mhxx/evidence_run.py --out "$R/catalog-evidence" -- \
  python3 -B tools/mhxx/vita_media_catalog.py --stores "$R/stores" --out "$R/media"
```

单片组装器只接已完成的原片 bake，不支持 `--prepare`、批处理或打包；先创建新的集合根，再调用一次现有 store 生成器。`sourceBakePlan` 记录该片实际 bake 的 `status.json` 与 SHA-256，成功回执只覆盖本片，不表示其余影片或游戏齐备。已存在的成功 bake 可直接从第二步开始，另用新输出路径。

v243 本次重建在 `build/native-title-v243/movie00-media-v2/`：`catalog.bin` 176 B，SHA-256 `ca254b26b0e5fb50c7d638f2693db9bb1cb344c1f5759adca0aaaac6e0d38fb1`；单片三文件 296,211,560 B，6,780 视频 AU、10,603 音频包、原容器时长 226,225,000 µs。独立核对了原 MP4 SHA、两路流 SHA，以及 `clip.idx` 的全部记录与 bake JSONL。设备只需 `catalog.bin` 与 `clips/`，按媒体子树契约放在 `ux0:/data/mhxx/data/native/media/`；宿主回执不部署。**这是单片静态资源，不是完整资源包，也不证明原版开场已能出画。**

### 从已有 store set 装配

```sh
python3 -B tools/mhxx/vita_media_catalog.py --stores SUCCESS_STORE_SET --out NEW_MEDIA_TREE
```

只复制每片三个 native 文件，流式写入／回读 SHA，不复制 MP4／原版 romfs／开发机中间物。
`catalog.bin` 为 MVMC v1：16 B header＋160 B record，record 为 `key[64]`／`dir[96]`，NUL 后全零。
key 严格升序、唯一；dir=`clips/`＋完整 resource-key SHA-256，无绝对路径或截断 hash；支持 1–4096 条。
上文历史十片的 catalog 1,616 B，SHA-256 `2eea8d31aa870b10ffed0329fca7b5619abfbdb2f0504b7099c11c2e2fd28f9a`；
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

组件、真实 Extractor、AAC／AVC data HLE 与 EOS／四事件已编入 v153：420 对象、零编译警告，生产／诊断双链接成功，并生成[未就绪集成候选 VPK](evidence/vita-mainline-movie-v1/mainline-integration-v153.md)。
catalog／store／native AAC 及独立 AVC/GXM/AudioOut 已在 v16 实机执行；**guest Extractor／Decoder／NV12／EOS／事件尚未实机，原版流程仍 0/5**。
部分时间戳／缓冲语义仍有限定证据，不能把单片播放通过外推为 SDK 全等价或所有片段通过。

## AAC-LC SDK 组件（独立播放已验证，主线待整合）

`native_aac.[ch]` 真实调用 public AUDIOCODEC module、SceAudiodec Init／Create／Decode／ClearContext／Delete／Term，
不是 AvPlayer 或成功 stub。仅支持 ADTS／LC／48 kHz／双声道／16bit；模块引用按 process lifetime 持有，
AAC library／decoder／ES／PCM 各自记录所有权，handle0 有效；Delete／Term 失败保留 owner，不先 free。
逻辑 ADTS 输入上限仍为 1536B；ES／PCM 在 Create 后按 SDK 返回需求分配并 256B 对齐，不预设需求必须等于调用者容量。
movie05 实机返回 ES 1792B、PCM 4096B、wordLength16；应用安全上界为 ES64KiB／PCM8192B。
返回实际 outputPcmSize，0 输出不捏造静音或 EOF；不能从 codec 名字猜每次实际输出量。
不新增未声明的 Flush／EOS API，不把 inputEsSize 的 raw 回读虚称为精确消费保证。

`movie_store_read_audio_frame` 复用已验证的前置原 ADTS header，从原文件一次读完整帧（CRC 在 9B header 内）；
原 `read_packet` 仍返回 raw AAC。容量不足不写 dst，bytes_read 在入口置0，短读返回实际部分且不成功。
全 51,490 帧实测最大 ADTS 989B，小于 SDK 1536B 上限，无需因此改写原音频。
`native-aac-final-review-v1` 核实 418 对象、零编译／入口警告、双链接及最终 ELF 中实际 decoder 定义。
v144 起加入下述 Decoder HLE 调用路径；native AAC/AudioOut 已在 v16 独立包有声验收，但 guest HLE 到游戏音频输出的整条链仍待接通。

## Decoder HLE：AAC／AVC 数据＋显式 EOS／四事件（不是完整 SDK／播放）

`movie.c` 在同一实际 RO 数据页安装独立的 19 槽 Decoder 表与 `audio/raw` MIME，保存真实 native context descriptor，
不复制 Android 私有 0xb4 对象，不把 host 指针暴露给 guest。17 个导入名保持不变。
仅接受真实音频 snapshot 的 AAC-LC／48 kHz／双声道／实际 ASC；Configure 的 NativeAac open 真成功才配置，Start 后才可提交。视频 flags0 已按原 AVC `(1,4,1)` 接 Configure→Start→Send 真实 guest AU→MV submit→Acquire 4 逻辑槽→GetOutputBuffer 两段 copy 成 tight NV12 777600→Release；MV 4 个 native lease、source metadata、8 keys、独立 `video/raw` MIME 已接，native hostptr／UID 不写 guest。

- AAC 的 input 1536B、PCM 8192B 均由原重编译 `_Znwj` 真分配 guest 内存，匹配 `_ZdlPv` 释放；guest_call 完整保存 Cpu 且不持 movie 锁。AVC 的 guest input 按真实源 max-AU 分配，输出目的 Buffer 由调用方提供，不预造四份 guest 输出池。
- AAC 为一个 input／一个 output slot；AVC 为一个 input／四个逻辑输出槽，各持真实 native lease。Acquire 最后 count 是剩余可取数量，不是字节数；已借出的槽到 Release 才复用。GetOutputBuffer 对两路都复制到预提供且跨度／容量合法的 Buffer.data，成功仅改 offset／size，保留 data／capacity／owns。
- Send 使用 r1/r2/r3 的 index/offset/size、STK0/1 的完整 int64 PTS 与 STK2 flags；支持 flags0 数据与 size0／flags4 EOS。原 main 生产者与 exact4 消费判断已静态证明，保留 caller EOS PTS；标记不占 native picture lease，不捏造图像／样本。
- 视频仅显式 EOS 后调用真实 EndInput／Stop，保留全部真实尾帧，provider 确认所有帧已 acquire／release 才发 EOS 标记；立即排空也即时唤醒。AAC 等已有 PCM 释放后才发零字节标记，不新增虚构 AAC drain API。
- RegisterEvents 读取真实 guest 16B／四 EventType 指针，复用原 nn::os Signal／Clear。producer 锁内准备通知／pin，锁外全 Cpu 保存后 guest_call；单调逐事件 revision 修复旧 Clear 覆盖新 Signal。Stop／重配置／析构不可跨活动 pin，未注册事件的 Stop 仍释放 configuring；非通用完整 SDK async 等价。
- Extractor **仍返回原 raw AAC**。HLE 根据验证过的源 ASC 与 raw 长度生成标准 7B、无 CRC 的 MPEG4 ADTS **传输封装**，逐字复制 raw payload 再调用 NativeAac；这不是原文件 header 的字节复制，也不伪称保留了原 CRC。没有新编码或假 sample。
- 只发布实际 SDK PCM 字节；0 PCM 不造静音／EOF。PCM 的 MediaData 为 `audio/raw`／真实 rate、channels，不携带压缩 AAC ASC。
- Delete／Term／guest free 任一步失败都保留剩余 owner 为 PENDING；销毁先检查进行中的 Configure／Stop，fail closed，不清 slot 后双删。

**该 Decoder HLE 子集尚不支持**：flags2／codec-config、seek、video Flush、完整通用 async 协议、游戏 SceAudioOut 消费、GXM 呈现及音画／skip／discard／clipEnd 调度。flags0 数据、flags4 EOS／真实视频 drain、四个 guest events 已编入候选包，但无本项目实机验收。
这些主线缺口与独立播放器的已验证后端必须区分，不能将 probe 的 native 指针直接塞入 guest Buffer。audout:u／IAudioOut→真实 AudioOut 已有源码与交叉编译检查（[消费源提交](evidence/vita-original-consumers-v1/consumer-source-commits-v154-v2/summary.json)）；菜单 BGM／音效、其它音频协议及原流程仍未闭合、未实机，不因该源接改写上述 Decoder 子集限制。
GetOutputBufferSize 对 audio 8192／channel-count<<12、video 777600，second 值 1 不宣称 buffer-count；GetBuffer 未就绪仍 fail closed／不改 caller，而非完整复现原 0x80000000＋清空行为；
未实现原 mode2 无 lease 的格式委派。GetLastError 只保留实际 native error，不把 local 状态编成 SceError。
因此该子集不代表 SDK 完全等价，也不能据此发可玩包。

首轮锁重入／owner 丢失、v143 虽编译通过仍被 ABI review BLOCK、最终 v144 修复均保留；
`native-decoder-aac-final-review-v1` 核实最终 SHA、19 个实际槽定义、418 对象／零警告／双链接及独立复核 OK。
辅助命名规则对 19 个 C11 `_Static_assert` 的发现原样保留，不以实际 C11 编译通过改写为 lint 全净。

视频准备事实另见 `movie-avc-sps-v1/summary.json`：扫描全部 32,915 AU，每片唯一 SPS，
均 coded 960×544／visible 960×540、max ref=4、max reorder=2，最大 AU 379,810B；这是全片集的离线 metadata。
movie05 的端上视频／drain 另由 v16 实机证明（本次 normal1531 + Stop4），不能把尾帧数写死或外推其它九片。

## Extractor 与元数据接口

`src/aot/hle/movie.c` 保留 17 个原导入名，并安装原始库确认的 16 槽 Extractor 虚接口。
真实映射 `0x04000000/0x1000/type4` 数据页先写后设 R，保存 HLE tag、MIME 与 32 个实际 context-slot descriptor；
不把 host 指针当 guest 地址，也不写可执行 ARM 代码。保护属于软件 guest view，不是硬件不可改。

- 仅真实 catalog／store 打开与双轨 header 通过才设源成功；reader 槽是转换资源的逻辑 key 适配，不实现任意自定义 reader 回调。
- 每轨保持 decode 顺序并预读真实 head；按 head 最小 PTS 选择，Read 不推进，Advance 才推进。
- Buffer 使用已核的真实字段；容量／offset／guest span 全检查，短读或不足不截断成功。
- Peek 空返回 0x2000，内部区分耗尽／未选轨／错误；真实读错 0x5007 一次并锁坏轨，不把它冒充成功 sample。
- Seek 目标来自 r2:r3，r1 不是 mode；EOF／错误后可恢复。没有当前时间时用最后真实 PTS；从无时间时采用明确的 PREVIOUS 恢复策略，不声称原栈未初始化行为的逐位等价。
- MediaData 返回实际 MIME、宽高、音频参数与轨时长；Find 为 bool、Int64 写 8B。未证 crop／frame-rate 不填默认值。
- D1 清 native owner，D0 清理成功并解锁后调用原重编译 `_ZdlPv`；close 失败保 owner，不能假释放。无效 ContainerType 也登记构造 ownership，但 impl 仍为零、方法不假 ready。
- 内存源、单轨媒体等未支持 case 明确非零；GetBufferedRange 不虚构缓存窗口；仅 H264／AAC scope，不生成其它 codec 的额外 4B tail。

独立复核拦下了初版 EOF 后 Seek 不可恢复；v138 虽编译通过仍被拒收，修复、原始 D0 证明及最终 v140 结果分别保留。
`native-extractor-final-review-v1` 核实零编译／入口警告与双链接，功能与实机结果仍未验。
当前源文件约 116KB，职责仍为电影 SDK facade／Extractor／Decoder／Buffer／MediaData；底层 SceAudiodec 已独立成组件，不为尺寸机械拆分。
随后还发现五个状态宏漏 `0x` 的数值错误；现已纠正并以 C11 断言约束，旧 v140／commit 不改判，见[原始修正记录](evidence/vita-first-native-release-v1/movie-wire-status-correction.md)。

## 保留的失败与纠正

原命令错误、movie01 的 discard-frame gate、movie02 中间容器时钟、movie07 色彩遗漏／encoder 时基量化均保留原始失败。
首批 store 的 status capability 消费与 ASC 算术问题已修；更后面的独立检查发现 audio record 错写完整 ADTS 范围，
旧 `movie00-store-v3`、`movie01-store-v1`、`movie02-store-v1` 虽工具 rc0，**被父拒收为 native-compatible 产物**，原文件不改写。
修复只把已验证的 raw range 写进索引；新 `movies-stores-v1` 才通过全字段检查，没有把 expected 改成错误格式。

完整运行与 SDK 证据入口：[首版准备记录](evidence/vita-first-native-release-v1/README.md)。

## 菜单 BGM／SFX 的游戏侧路径（静态查明，2026-11-17）

对 `references/repacks/switch_pack/updated/exefs/main` 的 NSO 符号表核实：该作音频走 **`nn::audio` AudioRenderer**
（93 个未定义导入：Voice 槽位／WaveBuffer／SubMix／FinalMix／MemoryPool／Splitter／Aux／BufferMixer／I3dl2Reverb／
DeviceSink／AudioRenderer 的 Open-Start-Stop-Close 与 SystemEvent），**没有 `nn::snd` 导入**。11 月 17 日记录的渲染器缺口已有后续实现。`src/aot/hle/audio_renderer.c` 提供 audren:u REV4，`debug/aot.log` 已记录 48000 Hz、240 samples/frame、182 voices 的 renderer 初始化。菜单 BGM 和音效仍待实机确认。

## `movie::` 的模块归属与 HLE 覆盖面（NSO 符号表核实，2026-12-11）

用 `tools/aot/nso.py` 的 `imports()`／`exports()` 核实三个模块（`references/repacks/switch_pack/updated/exefs/`）：

| 模块 | movie 导入 | movie 导出 | 说明 |
|---|---:|---:|---|
| `main` | **17** | **0** | `needed = multimedia.nss、nnSdk.nss` |
| `sdk` | 0 | 30 | 只有采集／裁剪服务端（`nn::grcsrv::IGameMovieTrimmer`、`nn_sf_sync_BeginTrim/EndTrim`、`ReportMultimediaError`），不是播放 |
| `subsdk0` | 1 | **917** | `movie::` 的真正实现方：`DecoderImpl::Start`、`NnCodecPlayer`、`nnPlayer`、`Buffer::Data`，以及 `android::NuPlayer/LiveSession/M3UParser` 那套 StageFright 衍生播放器 |

main 的 17 个导入**含构造、析构、数据访问及配置函数，没有直接导入 Decoder 播放控制方法**：`DecoderC1`、`ExtractorC1`、`MediaDataC1/D1/Clear/FindString/FindRect/FindInt32/FindInt64`、`BufferC1/D1/SetDataAndCapacity/SetRange/4SizeEv/6OffsetEv`、`SetCoreMask`、`SetAllocator`。即 main 只 `new` 出对象、拿到 vtable，**真正的解码调用经 vtable 间接发生，不产生符号导入**——所以"subsdk0 导出 917 个而 main 只导入 17 个"不是缺口，是分工。

`src/aot/hle/movie.c` 注册了上述 17 个导入和 16 个 Extractor、19 个 Decoder 虚表槽。符号前缀为 `_ZN5movie` 或 `_ZNK5movie`。SetCoreMask 与 SetAllocator 也有独立日志。缺少 `[movie]` 行无法单独判断是否构造成功或调用到了哪个槽。

### 影片资源名的静态来源（2026-12-12）

`f_34d408` 把第二参数作为编号传给 `f_9c8ce0`，格式 `%s%02d` 位于 guest `0x1755e92`，前缀 `movie\movie` 位于 `0x1755e99`。随后在返回地址 `0x34d490` 的间接调用中传入资源名。`f_98d5e0` 的分支索引 5 跳至 `0x98d63c`，读取 `[0x1850b20+5*4]=0`，在 `0x98d654` 调用 `f_34d408`，可生成 `movie\movie00`。这只证明存在该调用路径，尚未证实开机选中了它，也不能将引擎资源名直接当作 Extractor 收到的完整路径。

`f_87efc8` 另有固定字符串 `movie\movie06`。原稿将两处 data 重定位误判为 BSS，地址换算见[基准复用地图](mhgu-recomp-reuse.md)。原始字符串与表项见 `build/native-title-v243/evidence/draw-origin-{address-review,movie-prefix,movie-table}-v1/`。

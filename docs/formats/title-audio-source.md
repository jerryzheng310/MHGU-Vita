# 原版标题音频：输入身份与未完成项

MHGU 1.4.0 的 `nativeNX/loc/arc/title.arc` 中，使用原二进制类名和 `(crc32(name) ^ 0xffffffff) & 0x7fffffff` 核对：`0x79c47b59 rSoundSourceADPCM`（70 条，解压后总计 2,084,592 字节），`0x15d782fb rSoundBank`（2，`SBKR` v4），`0x1bcc4966 rSoundRequest`（2，`SRQR` v5），`0x167dbbff rSoundStreamRequest`（1，`STQR` v8）；另有任务、随从、脚本三类。`menu_cursor_1` 来自原 ADPCM 成员。不能根据文件名改绑按钮声，原音频事件和 bank/request 语义仍由游戏决定。

散文件 `nativeNX/sound/bgm/title/wav/bgm_title.opus` 为 783,768 字节，SHA-256 `ed79aa5d55b5316dfed5b948557d21af9dc4d070d675be20ce37039c4a7190a0`。不是 Ogg Opus。按 [vgmstream 的 Capcom/任天堂 Opus 头解析](https://github.com/vgmstream/vgmstream/blob/master/src/meta/opus.c)核对原片：外层 `+0x00` 是 3,033,087 个有效样本帧，`+0x08/+0x0c` 为循环 `[639742, 2942501)`；`+0x1c` 指 `0x30` 的 `0x80000001` 头。`+0x39` 为双声道，`+0x3c` 为 48 kHz，头内 `+0x1c`（文件 `0x4c`）preskip=120。`0x50` 的 `0x80000004` data 头后，`0x58` 起逐包为大端 u32 长度和 final range，随后是原 Opus 包。

libopus 1.6.1 离线独立解码 3160 个包，每包回 960 个样本帧，final range **3160/3160** 与原包头相等。共 3,033,600 个解码样本帧，裁掉开头 120、末尾 393，保留原声明的 3,033,087；双声道 S16 LE SHA-256 `c64703b330d015a4a6744fcb3449fa95b6c1c9ee8e1b9d89f30162aebdf29ea0`。循环区间相对已去 preskip 的轴，不用压缩包位置代替。首次把 `0x4c` 误读为零的失败记录保留，`title-bgm-libopus-verify-v2` 是独立修正后验证。

## 标题音效 DSP 与离线重建

`rSoundSourceADPCM` 的 DTI vptr `0x1994614`（不要当作实例 vptr），`+0x1c` 构造 `0xd6a8cc`，实际对象 vptr `0x19944a0`，其 `+0x2c → 0xd6ad4c`。原 `0xd6ae58` 读 0x18 字节 v2 头，`+4` 半字为声道数，`+8` 是每声道有效编码字节，`+0xc` 是时长 float（不用它猜采样率）。`0xd6af54` 逐声道读取 0x60 字节原头（装入内存时以 0x80 步长放置）；声道头 `+0…+0x1f` 是 16 个 i16 系数，`+0x48/+0x4c` 是原样本帧数与采样率，`+0x50` 循环启用位。70 个实际成员历史值及 loop flag 都为零，`+0x58 = frames−1`。原 `0xd6b8f0…0xd6b928` 以 256 字节块从文件布局去交织，单声道编码区向上取整至 256 字节。

每个 DSP 帧 8 字节：首字节高四位 predictor、低四位 scale shift；之后 14 个 signed4 按高 nibble 先。按 [DSP 解码算式](https://github.com/vgmstream/vgmstream/blob/master/src/coding/ngc_dsp_decoder.c) 保留每声道历史：`sample = clamp16((nibble * (1 << shift) * 2048 + 1024 + c0*h1 + c1*h2) >> 11)`，去除对齐 padding。实际 rate 分布：48,000 Hz 61、8,000 Hz 5、24,000 Hz 2、32,728 Hz 1、44,100 Hz 1。五条 8 kHz 原成员共享相同原内容且编码数据的样本 nibble 全零；在 WAV 中保留原静音，不补音效。

```sh
R=build/native-title-v243
python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/title-audio-pcm-new" -- \
  python3 -B tools/mhxx/stage_title_audio.py \
  --romfs references/repacks/switch_pack/updated/romfs --out "$R/title-audio-pcm-new"
```

`tools/mhxx/stage_title_audio.py` 需要宿主 `libopus.so.0`（已验证 1.6.1）；不带进 PSV。生成 70 个 `<sha256(原 80B ARC key)>.wav` 和 `bgm_title.wav`、源与输出身份清单。已逐项重读 WAV 与来源，PCM 共 19,362,656 字节，未重采样。验证脚本第一次取错 ARC 头大小、第二次错误把静音视为损坏，均保留；`title-audio-pcm-inspect-v3` 验证了静音成员的原编码。

证据：`build/native-title-v243/evidence/{title-audio-source-identities,title-bgm-libopus-verify-v2,title-adpcm-original-load-v2,title-sfx-dsp-census,title-audio-pcm-stage,title-audio-pcm-inspect-v3}/`。这些 WAV 本轮只作离线产物，未进入资源包。`audout:u` 的真实 AudioOut 不表示原 bank/request/mix 已接通，不在标题流程外放这些声音冒充验收。

## 原引擎音频接缝（静态）

原 `main` 在 `0xdfce1c/2c/3c` 创建三个 `nn::codec::OpusDecoder`；`sdk` 软件类的 `Initialize 0x252b5e8` 经真实 `opus_decoder_init`，`DecodeInterleaved 0x252b678` 从 8 字节包头后传包给原 `opus_decode`。两条 PLT 分别 `0x28430f4 → 0x2c5535c` 与 `0x28434a8 → 0x2c55498`，由 `R_ARM_JUMP_SLOT` 确认。这里没看到这条路径依赖硬件 Opus 服务；优先保留原解码和 stream request，不以离线 WAV 替换原 BGM 状态。该静态证据不是 `bgm_title` 已经实际打开或播放。

`0xdfe04c` 调原 `InitializeAudioRendererParameter`，其后写 48,000 Hz、每 renderer 帧 240 样本、182 voices、1 sink。`0xdfe088` 的虚调用会改其余字段：`0x5d8ff0` 写 config `+8=2`，`0x5d9010…1c → 0x6da498 → 0xde95cc → 0xdea0dc → 0xdea2c0 → 0xdff73c` 把 mode 2 送入声引擎；`0xdff9ac → 0xdfde90` 走 mode 2 构造，`0x1996228` 的 `+0xc` 是 `0xdfb0c4`，写 **140 mix buffers、7 submixes、70 effect slots、182 splitters、1092 destinations**。不能以模式选择前的默认 1 mix、0 effect 代替。`sdk` `0x25a7dc8` 给 wire revision `0x34564552`（REV4）。

CMIF `audren:u` cmd 1（`0x25af0b0 → 0x25afb60`）发送 52 字节参数，返回 u64 work size；cmd 0（`0x25aeff0 → 0x25af2d0`）发送同参数、`+0x38` u64 work size、`+0x40` u64 ARUID，发送 PID 和两份 copy handle，返回 renderer 对象。`0xdfe090/dfe0d8` 间用该尺寸按 0x1000 对齐分配。按 SDK 自带 CPU renderer 的 `0x25b5e74` 及 REV4 splitter 分支独立计算，上述配置是 `0x1dd000`；**不是** Switch 系统实际 CMIF 回复的测量。Vita HLE 按这些配置核对 work size、两份 copy handle（TMEM 在前、当前进程在后）、对齐与整段 guest RW 映射，不另分配一份 guest work buffer。配置入口和算式证据：`build/native-title-v243/evidence/{title-opus-sdk-and-audren-abi-v2,title-audio-original-config,title-audren-boot-config-first-word,title-audren-main-constructor-callers,title-audren-config-virtual-selectors,title-audren-cmif-wire,title-audren-sdk-worksize-rev4}/`。

## Vita REV4 源码接入（已链接、未实机）

`src/aot/hle/audio_renderer.c` 注册 `audren:u`，用原 `RequestUpdate` 协议、Vita 原生事件与 AudioOut MAIN；现有 `audout:u` 不替换。原 5 ms tick 每次渲染 240 帧，输出线程以 128 帧 S16 双声道块从 FIFO 提交，不把原事件节拍改成 AudioOut 块长。停止时排空剩余数据，最后不足 128 帧的块补静音；只有负 AudioOut 返回值记为错误。不是从离线 WAV 放音。

- `0x259feb8` 的 pool 槽数为 `effects+4*voices`（mode 2 是 798）；`0x25a5d4c` 只写 dirty SNDI/SNDD，`0x25a5f14/18` 末尾按 16 字节对齐。更新保留未改路由，且 `0x25c0eac/ee4` 给每 splitter 的容量是 `destination_count/splitter_count`。
- `0x25a7444/74d4` 对未用 channel/voice 只写 active flag；`0x25a3fbc/4310` 对未用 mix 也只保证 `+0xc`，按原 0x930 槽位更新，不能拿未初始化的 ID 覆盖 mix 0。原 `0x25a41b0` 的无目标 `0x7fffffff` 归一为内部 `-1`。
- proxy `0x2c397d8` 的 `+0x20/+0x38` 分别调用 `0x25af6dc/0x25af758`（cmd 4/10），缓冲顺序是状态 out、performance out、参数 in。REV4 状态回复含 0x10 performance 状态段、0xb0 behavior 段；当前配置不写 performance 数据，非空的第二个输出缓冲明确拒绝。启用但未支持的 Delay（type 3）和未知 effect 返回非零结果，不作空处理后报成功。

`title-rev4-font-archive-v1`、`title-rev4-font-production-link-v1`、`title-rev4-font-scene64-link-v1`、`title-rev4-font-link-inspect-v1`：432 个 ARM 对象，生产和 Scene64 ELF 均完成链接、无强未定义符号，生产服务表包含 `audren:u`，Scene64 ELF 字节未变。这只验证接入与链接。原 bank/request 仍待接入；pool 目前仅状态确认，完整映射语义、IAudioDevice 部分命令、两 MAIN port 并存、实机首帧 Update/事件、音质和时序仍未验。原写端证据：`build/native-title-v243/evidence/{title-audren-sdk-pool-and-splitter-capacity,title-audren-sdk-splitter-input-actual,title-audren-rev4-update-writers-v1,title-audren-rev4-proxy-record-v1,title-audren-rev4-buffer-order-v1}/`。

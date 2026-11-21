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

CMIF `audren:u` cmd 1（`0x25af0b0 → 0x25afb60`）发送 52 字节参数，返回 u64 work size；cmd 0（`0x25aeff0 → 0x25af2d0`）发送同参数、`+0x38` u64 work size、`+0x40` u64 ARUID，发送 PID 和两份 copy handle，返回 renderer 对象。`0xdfe090/dfe0d8` 间用该尺寸按 0x1000 对齐分配。按 SDK 自带 CPU renderer 的 `0x25b5e74` 及 REV4 splitter 分支独立计算，上述配置是 `0x1dd000`；**不是** Switch 系统实际 CMIF 回复的测量。Vita HLE 仍须验证对应工作区、写回边界和 transfer memory。

240 帧是原 renderer 的 5 ms 更新步长，不是 Vita AudioOut 的 64 帧粒度；不能直接将 240 帧作为一个 `sceAudioOutOutput` 块，也不能把事件节拍改成 1024 帧。端上仍需接真实输出／事件以及原 bank/request，不能以离线 PCM 代替。证据：`build/native-title-v243/evidence/{title-opus-sdk-and-audren-abi-v2,title-audio-original-config,title-audren-boot-config-first-word,title-audren-main-constructor-callers,title-audren-config-virtual-selectors,title-audren-cmif-wire,title-audren-sdk-worksize-rev4}/`。

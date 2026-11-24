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
- proxy `0x2c397d8` 的 `+0x20/+0x38` 分别调用 `0x25af6dc/0x25af758`（cmd 4/10），缓冲顺序是状态 out、performance out、参数 in。REV4 状态回复含 0x10 performance 状态段、0xb0 behavior 段；当前配置不写 performance 数据，非空的第二个输出缓冲明确拒绝。未知 effect 返回非零结果，不作空处理后报成功；type 3（Delay）自 `title-audio-hle-gaps-v1` 起按参考实现，见“距‘菜单有声音’的具体缺口”第 3 条。

## 标题 BGM 与菜单音效的实际链（静态已核）

BGM 与 SE 是两条独立链，都落到 audren voice，**不经 `audout:u`**（main 不导入 audout；movie 的 AAC 才走那条）。

**BGM**：`title.arc`（2,021,385 B，SHA `ab8acf08…`）成员 74 `sound\bgm\title\bgm_title` 是 961 B 的 STQR v8，与散文件 `nativeNX/sound/bgm/title/bgm_title.stqr` 相同；它的 3 个 stream 中第 0 个是 `sound\bgm\title\wav\bgm_title`（783,768 B opus，SHA `ed79aa5d…`，48 kHz stereo，loop `[639742,2942501)`）。main 里没有 `bgm_title` 字符串，唯一的静态名字引用是 data `0x1818ca8–0x1819378` 表里的 `(0x16e1f83a, type 0x167dbbff)@0x1819090`（同表 `0x1819088` 是 `snd_title` SRQR，`0xcefcc086/0x1bcc4966`），hash 规则仍是 `crc32(name)^0xffffffff`。

声音系统全局 `0x1a3cd18`、vtable `0x1969750`、构造 `0xdff548`（由 mode2 路径 `0xdea2c0` 调用）；`0xdfe57c` 建 8 个 `0x378` 字节的 stream player，每个由 `0xdfcd80` 建 3 个 `nn::codec::OpusDecoder`（`0xdfce1c/2c/3c`）并 `0xdfce4c Initialize(48000,2)`；`0xdfee70` 解码、`0xdff0cc` 经 `CopyMemoryPoolData` 入池、`0xdff104` `AppendWaveBuffer`；voice 的 SampleFormat=2（`0xdfc3ac`）。**即 Opus 由原 sdk 解成 PCM 再送 fmt2 voice，audren 不接 Opus voice**。sdk AOT：`Initialize 0x252b5e8 → opus_decoder_init 0x251d044`、`DecodeInterleaved 0x252b678 → opus_decode 0x251eb9c`，无 HLE codec。audren 命令入口：Open cmd0 `0xdfe0d8`、GetWork cmd1 `0xdfe090`、RequestUpdate cmd4/10 `0x15f10cc`（调 `0xdf8634/8a3c/8b40/9130`）、Start/Stop `0xdfe24c/0xdfe2b0`。

**SE**：`title.arc` 成员 13/14 是 `sound\se\title\snd_title` 的 SBKR（13 个 source，type `0x79c47b59`）与 SRQR（14 个 entry）；72/73 是 `snd_sys_lb`；0–12 与 15–71 是 70 个 `rSoundSourceADPCM`。`snd_title` 包含 `menu_cursor_1/2/3`、`color`、`sys_kettei`、`sys_cancel` 等，bank entry 自带 ID（menu_cursor_1/2/3 = 1/2/3、color = 5、sys_kettei = 6、sys_cancel = 11），SRQR 按这些 ID 引用；实际取用由运行期 request ID 决定。ADPCM **不在 CPU 侧解码**：loader `0xd6ad4c` 读 `0x18/0x60` 头（`0xd6ae58/0xd6af54`），`0xd6b8f0` 只用 `0x15efe30` 按 256 B 去交织并保留 ADPCM 原字节；sdk 无 adpcm 符号；播放请求 SampleFormat=6（`0xdfcc34`），解码在 audren voice 侧（本项目 `ar_adpcm_next` 读 `ds_addr` 38 B 与 `wb->ctx` 6 B）。

**静态不可定**：标题状态机 `0x87ba80/0x87bd54/0x87c25c` 与光标 `0x74ee98` 内都没有到声音系统（`0x6da…`/`0xdef…`）的 BL，所以 BGM/SE 的触发点与具体 request ID 需运行期 hook `0x1a3cd18` vtable／`0xdfcd80`／`0xdff104` 才能定。

## 距“菜单有声音”的具体缺口

1. **部署（目前 0 件到设备）**：需要 `ux0:/data/mhxx/data` 下出现 `nativeNX/sound/bgm/title/bgm_title.stqr`（961 B）与 `.../wav/bgm_title.opus`（783,768 B），以及 `title.arc` 的 70 ADPCM + 2 SBKR + 2 SRQR + 1 STQR（或对应 store 行）。现状：`stage_title_audio.py` 只产宿主侧 70 个 WAV 与 `bgm_title.wav`（文档已写明未进资源包）；`native_cpu_resources.py` 只支持 LMT/SPK/GUI/GMD/GFD/GII，不跑 `title.arc`，无 sound profile（catalog 25 行 = GUI11+GMD13+SPK1，sound 0）；`pack_v243_boot_resources.py` 只打 root.arc 92 B index+1 SPK+serial+shader+media，两个标题 ARC 显式 inactive、`menuAudioSupported:false`。
2. **类型放行**：`native_resources.c` 只接受 `0x76820d81/0x02358e1a/0x22948394/0x242bb29a/0x2d462600/0x07f768af/0x241f5deb`；sound 的 `0x79c47b59`（SBKR）/`0x15d782fb`/`0x1bcc4966`（SRQR）/`0x167dbbff`（STQR）/`0x15542770` 全走原 factory 而 store 无对应行。
3. **HLE**：`audio_renderer.c` 已有 REV4/混音/splitter/voice 状态回写与 fmt 2/3/6 解码。
   - **本轮已实现（未实机）：`IAudioDevice` 音量。** 原四处 `SetAudioDeviceOutputVolume`（`0xdfd97c/0xdfd9a8/0xdfd9d4/0xdff49c`）经 PLT 导入 `nn::audio::SetAudioDeviceOutputVolume(char const*, float)`，sdk `0x1b24c4` 调接口槽 `+0x2c`，即 `IAudioDevice` 进程函数表第 7 项 = **CMIF cmd 7（SetAudioDeviceOutputVolumeAuto）**；getter 在 sdk `0x1b2648` 调 `+0x30` = cmd 8（GetAuto）。指令原文、槽表与进程函数表见 `build/native-title-v243/evidence/title-audio-hle-gaps-setcmd-proof-v1/`；只读参考 `references/SUYU-GURecomp/src/core/hle/service/audio/audio_device.cpp`（同名表 1/2/7/8）。语义：cmd 7 收 0x100 字节设备名输入缓冲＋裸 f32，缓冲缺失/不可读回 `R_INVALID_ADDRESS`，非有限值回 `R_INVALID_ENUM`，只有活动设备名（本 HLE 报告的 `AudioTvOutput`）才写音量，其它合法名成功但不改值；cmd 8 返回所存值，默认与无名时为 `1.0f`。所存音量按参考 `audio_device.cpp:67/71` 存于共享 sink、由 `sink/sink_stream.cpp:35` 以 `system_volume * device_volume * yuzu_volume` 乘入最终 s16 的方式，在本 HLE 的最终输出转换处（`ar_to_stereo`，即 FIFO/AudioOut 块的生成点）乘以该音量再钳位。
   - **本轮已实现（未实机）：effect type 3（Delay）。** 参考 `references/SUYU-GURecomp/src/audio_core/renderer/effect/delay.{h,cpp}` 与 `command/effect/delay.{h,cpp}`：0xC0 effect 记录的参数在 `+0x20`（与 type 4/5 同型，Q14 增益），validate 按参考的 `IsChannelCountValid` 收 `channel_count_max`/`channel_count` ∈ {1,2,4,6} 且 `ch <= ch_max`、逐通道 mix 偏移 < `AR_MIXBUF_MAX`、`delay_time_max`/`delay_time` ≤ 1000 ms（分配上限）；update 照现有 reverb 模式（raw 拷贝＋变更时 init/update、type 变化时 free，复用 `ar_dl_*`，`delay_time` 被 `delay_time_max` 钳位）；`ar_apply_effects` 逐样本做参考的逐通道 feedback 矩阵（1/2/4/6 四种）、一阶 lowpass 反馈与 dry/wet 输出，未启用仍是 in→out 拷贝。未知 type 仍拒绝，type 3 不再走 `ar_warn_unsupported_effect_locked`。
   - **本轮已实现（未实机）：memory pool 记录校验；映射语义已静态判定为恒等，不新建映射层。** 0x20 输入记录就是 `nn::audio::MemoryPoolInfo::InParameter`：`+0x00` u64 guest 地址、`+0x08` u64 size、`+0x10` u32 state；客户端 `MemoryPoolInfo::Prepare`（sdk `0x1a3c48`）每条只写 0x14 字节并返回 0x20 步长，所以 `+0x14..0x1f` 未定义、本 HLE 不读（只读 `in_use` 的是服务端自己的 pool 对象 `+0x18`）。输出侧 0x10 记录只有 `+0x00` state：`InfoUpdater::UpdateMemoryPools`（sdk `0x1bd02c`）在回复头 `+0x08` 写 `n*0x10`、`+0x3c` 累加同一值，并要求输入段等于 `n*0x20`，与现有回执布局一致。映射语义是指令级恒等：attach 调 `nn::audio::dsp::MapUserPointer`（GOT `0x857814` → sdk `0x1c698c`，函数体只有 `mov r0, r2; bx lr`，把传入的 CPU 地址原样回给 `pool+0x08`），`UnmapUserPointer` 是空函数，`MemoryPoolInfo::Translate`（`0x1be9c8`）与 `AddressInfo::GetReference`（`0x1bf328`）都算 `dsp + (cpu - pool_base)`，于是结果就是 cpu 地址本身；voice 的 wave buffer 与 ADPCM loop context 都经 `PoolMapper::TryAttachBuffer`（调用点 `0x1c1bf0`/`0x1c1c30`，context 地址在记录 `+0x20`、大小 `+0x28`）登记，HLE 用 `ar_guest_read` 按同一地址读同一份内存，已覆盖（对照只读参考 `memory/pool_mapper.cpp:135/139` 的 `SetDspAddress(GetCpuAddress())`）。因此本轮只做记录校验（`ar_validate_pools`）：state 必须落在 `MemoryPoolInfo::State`（0..6，越域回 `R_INVALID_ENUM`）；只有 RequestAttach(4)/RequestDetach(2) 会让服务端看地址段（`PoolMapper::Update` `0x1bf0cc`：`0x1bf0f8/0x1bf10c` 拒零值，`0x1bf118` 按 `MemoryPoolType::AddressAlignment == SizeGranularity == 0x1000` 要求 4KiB 对齐），故这两种 state 还要求整段落在 guest 范围内，否则回 `R_INVALID_ADDRESS`；其它 state 按 SDK 行为除 state 外什么都不看。回执语义不变（4→5、2→3、其余原样），校验全在 `ar_parse_update` 内、任何状态改动之前。标题只有一个 `AcquireMemoryPool` 点（main `0xdf89cc`，`0xdf89d4` 随即 RequestAttach），其缓冲在 `0xdf8798/0xdf879c` 把 size 向上取整到页、`0xdf87d8` 以 0x1000 对齐分配后于 `0xdf8814` 登记，所以这几条检查不可能拒掉原服务会接受的帧。证据：`build/native-title-v243/evidence/title-audio-pool-semantics-v1/`；构建：`title-audio-pool-{compile-probe-v2,archive,production-link,scene64-link,inspect}-v1`（434 对象，生产 ELF 160,480,024 B、SHA `6ca9d37f40bf4b798faea8194279e24bd110a36737c253fce45faefc3fde78a6`，无强未定义；Scene64 ELF SHA 仍 `fa2ba84961a693ee8ff00fc97bed8d83015d27534e2812c9e08f8a170ba141d6`）。
   - **仍开放**：memory pool 的运行期 state 序列与实际 attach 结果未验（本轮只到静态与链接），原服务端把 pool 当设备地址登记、本 HLE 从不写 pool 内存（sink/effect 缓冲用内部宿主缓冲，这条既有差异未改也未验）；movie 的 `audout:u` MAIN（1024 帧）与 audren MAIN（128 帧）并存仍未验；音量与 Delay 两条路径都只做了编译/链接验证，实机取值、时序与音质未验。

上述都是静态事实与缺口清单，不是“已能出声”；任何一项未闭合前不得声称标题 BGM 或菜单音效可用。

`title-rev4-font-archive-v1`、`title-rev4-font-production-link-v1`、`title-rev4-font-scene64-link-v1`、`title-rev4-font-link-inspect-v1`：432 个 ARM 对象，生产和 Scene64 ELF 均完成链接、无强未定义符号，生产服务表包含 `audren:u`，Scene64 ELF 字节未变。这只验证接入与链接。原 bank/request 仍待接入；pool 的字段布局与恒等映射已静态证死并已加记录校验（见上一节），但运行期 state 序列、IAudioDevice 部分命令、两 MAIN port 并存、实机首帧 Update/事件、音质和时序仍未验。原写端证据：`build/native-title-v243/evidence/{title-audren-sdk-pool-and-splitter-capacity,title-audren-sdk-splitter-input-actual,title-audren-rev4-update-writers-v1,title-audren-rev4-proxy-record-v1,title-audren-rev4-buffer-order-v1}/`。

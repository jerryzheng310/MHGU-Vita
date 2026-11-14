## Result
v12 的 `stage6/result5` 是 Create 后校验拒绝，不是 Create 失败：`native_aac.c:320-331` 把 `maxEsSize/maxPcmSize` 当作调用者容量，与 1536/8192 比较；公开真实客户端 wiliwili 则是在 Create 成功后读取这两个字段再分配（L517-L532）。官方公开头文件只写 “maximum size”，未说明方向；但 Vita3K/ScarletNX 对 ADTS 写入 `1536+0x100=1792`，若真机一致，`:322` 就会拒绝。v12 未记录三值，不能断定是哪一项；修复应保留硬上界并记录三值，而不是删门。

`wordLength` 是输入而非 Create 返回需求：`audiodec.h:48` `#define SCE_AUDIODEC_WORD_LENGTH_16BITS 16`，`:192` `wordLength; //!< PCM bit depth`，单位 bit、值 16；Create rc=0 已表示 SDK 接受该 16-bit 请求（否则应返回 `:30` 的 `INVALID_WORD_LENGTH`）。ADTS 应整帧传：本地 `:560` 整帧 `memcpy`，wiliwili 对 AAC 无 skip、直接传 `avpkt->data`，VitaMediaDeck 传 `packet->data` 且 `input_is_adts=1`；不要剥头。

## Evidence
- `native_aac.c:322`: `if (aac->ctrl.maxEsSize > NATIVE_AAC_MAX_ES_BYTES) {`；`:325` 同理 PCM；`:328` wordLength。三处是 `stage6/result5` 的唯一来源。
- `native_aac.c:219-220` 只分配 `NATIVE_AAC_MAX_ES_BYTES`(1536)；`:566`/`:569` 每次 Decode 又重写 max，覆盖 Create 返回值。
- wiliwili Create 后读 `ctrl.maxEsSize/maxPcmSize` 再赋 `pEs/pPcm`：https://github.com/xfangfang/wiliwili/blob/yoga/scripts/psv/ffmpeg/ffmpeg.patch#L517-L532
- Vita3K AAC：`ctrl->es_size_max = ...MAX_ES_SIZE; if (info.is_adts) ... += 0x100;`：https://github.com/Vita3K/Vita3K/blob/master/vita3k/modules/SceAudiodec/SceAudiodecUser.cpp#L194-L199
- ScarletNX 注释 “its sizes written back (maxEsSize at 0x10, maxPcmSize at 0x1c)”：https://github.com/scarletnx/ScarletNX/blob/main/src/vita/hle/audiodec.c#L94-L96
- ADTS 整帧：wiliwili AAC policy 无 skip（L740-L744）、`memcpy(ctx->ctrl.pEs, buffer.data, ...)`（L567）；VitaMediaDeck L404/L507-509。
- `avc_probe_audio.c:226-237` 格式串有 7 个转换符但只传 6 个实参，v12 的 `declared_ch=0` 是缺参 UB，不是声明 ch=0。

## 最小安全修复
1. 新增 `NATIVE_AAC_ES_ALLOC_BYTES = SCE_AUDIODEC_AAC_MAX_ES_SIZE + SCE_AUDIODEC_ALIGNMENT_SIZE`（1792）；ES 按 1792 分配，PCM 仍 8192；保留 1536 为最大 ADTS 帧。Create 参数不变（v12 已证 rc=0）。
2. `created_decoder_supported` 改为：`maxEsSize >= 7 && <= 1792`；`maxPcmSize >= 4 && <= 8192 && %4==0`；0 视为无效并拒绝（不是“未报告”）。`wordLength` 不从 Create 返回值判断，Create 前确认输入 16，Create 后只记录。
3. decode 删除 `:566`/`:569` 的 max 重写，保留 Create 返回值；尾部 `memset` 到 1792；输出仍以 8192 为硬上界。
4. 在 `NativeAacStatus`/probe log 增加 `post_create_wordLength/maxEsSize/maxPcmSize`；补 `avc_probe_audio.c` 缺失实参 `NATIVE_AAC_CHANNELS`。
5. 可选严格顺序：Create 前 `pEs/pPcm=NULL、max=0`，Create 后按 `ctrl.max*` 分配再赋指针；与方案 1 等价，改动更大。

## 关键风险
- 1792 来自公开客户端/模拟器，不是 Sony 公开常量；必须靠新增日志确认真机返回。若真机 `maxPcmSize>8192`，应拒绝而不是扩容。
- 若真机 Create 返回的 `wordLength` 非 16 且非 0，忽略该字段可能误读 PCM；日志需报警，必要时再收紧。
- 若 Create 对非空 `pEs/pPcm` 有隐藏要求，保留当前预分配方案最稳；Spyro 客户端在 Create 前设置也能工作，说明两种顺序都被接受。
- `validate_adts` 的 48k/LC/stereo 单块限制是本地支持子集，不是 SDK 要求；不要因修复 Create 放宽它。

## Open questions
none
## 结论
当前 v13 音频源码**静态编译未见硬错误**，但**实机交付 BLOCK**：存在已证实的错误快照丢失，以及可能导致“本地判失败→无声”的严格 Decode 后门槛；本次只读，未编译/未运行，不能给 rc0 或有声证据。基线 `source-before` 是 v12，以下行号均取当前 v13。

## 已证实 PASS
- **reset 不越界（父重点）**：v13 已用实际容量，非写死 8192。`native_aac.c:547-571` 按 `align_up(maxPcmSize)` 分配并置 `pcm_capacity`，`:722` 为 `memset(pcm,0,pcm_capacity)`；`:383` 只接受 `bytes<=pcm_capacity`。无 8192 越界路径。
- **Create 后取 max 再分配**：`native_aac.c:474-484` Create 前 pEs/pPcm=NULL、max=0；`:526` 校验返回的 max；`:547-571` 按实际 max 分配并绑定。
- **Decode 不改 max**：`:633-642` 只写 pEs/inputEsSize/pPcm/outputPcmSize/pInfo，maxEsSize/maxPcmSize 保持 Create 返回值。
- **ADTS 真实长度**：`validate_adts`（约 `:221-264`）校验 12-bit frame_length==frame_bytes，并校验 profile1/freq3/ch2/block0；store 读的是 header+完整 payload，长度一致才进入 Decode。
- **Delete/Term 失败保留 owner**：`native_aac.c:143-180` Delete 失败不 Term/free，Term 失败保留对象与剩余 owner；`:731-766` close 失败时 `*aac` 不置空，cleanup_error/cleanup_stage 保留。open 清理失败亦返回非 NULL pending 对象（约 `:490-570`）。
- **join-before-free**：`avc_probe_audio.c:192-216` join；`:997-1105` shutdown 先 join，`:1051` 仅在成功 drain 后 ReleasePort，`:1071` 之后才 close AAC/store；join 失败直接保留，不关 owner。worker 只经 `:135-153` 写状态和 cond，不调用主 log 回调；worker 主体 `:221-415` 无 `audio_log`/SceIo 日志写。

## BLOCK / 风险（可达）
- **BLOCK-1 已证实：decode 失败会清空 ctrl 快照。** `avc_probe_audio.c:148` 无条件用 `aac_status->ctrl_at_create` 覆盖 `g_audio.ctrl_at_create`；worker 在 `:301` 将 `aac_status` 清零，`:306-308`（DECODE）和 `:326-327`（PCM_CONTRACT）把该零值传入。start 时 `:571-572` 保存的真实 max/alloc 快照，在任一解码/PCM 契约错误后变成全 0，`ctrl_valid=0`。可达路径：任一帧 Decode 返回 FORM/UNSUPPORTED/NATIVE → worker_error → 后续 snapshot/日志丢失 Create/alloc 证据。这不是无声原因，但使实机失败无法归因，交付证据不成立。
- **BLOCK/风险-2 可能造成本地无声：Decode 后强校验 pInfo/wordLength。** `native_aac.c:355-390` 将 `isAdts/ch/samplingRate/isSbr` 的 0 视为冲突，`:668-681` 对任何冲突返回 UNSUPPORTED 且不暴露 PCM。v12 设备日志只证明 Create 后五字为调用方预填值（无法区分 SDK 回写）；v13 无 Decode 设备证据，固定客户端 patch 也从不读 Decode 后 pInfo。若 SDK 在 Decode/ClearContext 清零或改写这些字段，或改写 wordLength，第一帧即被判 UNSUPPORTED → 全程无声。这是“本地错误造成无声”的可达风险，需实机首帧验证。
- **风险-3 全 0 PCM 被当成功。** `native_aac.c:659-665` 对 0 PCM 返回 OK，worker `:315-322` 只计数跳过；若 SDK 对所有 AU 都输出 0，finish 可返回 OK 且 `written_samples=0`，即“无声但成功”，无最低可听输出门槛。
- **API 级生命周期竞态（当前主程序单线程，不可达）**：`avc_probe_audio.c:697-711` 在 `pthread_create` 返回后才置 `worker_created=1`；若允许其它线程在此窗口调用 cancel/shutdown，会看到 0 而跳过 join，随后关闭 port/aac 时 worker 已启动，存在 UAF/双用。当前 main 串行调用，故不构成现场 BLOCK，但作为公开 API 需修。

## 未覆盖
未实际编译、链接、运行或 PSV 验证；未查 SDK 内部实现，无法证明 Decode 是否回写 pInfo/wordLength。停止条件：只读审查，未改文件。
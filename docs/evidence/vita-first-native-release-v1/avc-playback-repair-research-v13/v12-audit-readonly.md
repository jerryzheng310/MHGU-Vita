## Result
v12 日志**否证**“探针渲染循环导致卡顿/静音”：静音来自 AAC 打开失败，AAC 从未产出 PCM；播放按源时间轴准时（17.08 s / 510 输出 ≈33.35 ms ≈ 源间隔 33.37 ms），单帧预算未超。真正已触发的缺陷是 **B 帧 PTS 非单调 + 按解码序显示、按序数排程导致可见抖动**，以及约 10.3 ms/帧的未计时残差无法归因；`copy` 只占 0.22%。

## Evidence

**1) AUDIO 原文（父方“echo 错误”结论须纠正）**
- `debug/avc-abi-probe-v12.log:92` `AUDIO aac-open result=5 stage=6 native=0x00000000 init_error=0x00000000 create_error=0x00000000 … library_owner=0 decoder_created=0 module_state=0 object_nonnull=0 header=native_aac.h:151` → result=5 即 `NATIVE_AAC_UNSUPPORTED`(native_aac.h:135)，不是成功。
- `:93` `AUDIO aac-info valid=1 post_create_size=0x00000014 post_create_isAdts=1 post_create_ch=2 post_create_samplingRate=48000 post_create_isSbr=0 …` → **五字段与声明完全一致，旧“echo 不符”诊断为无证据误诊，正式撤回**。
- `:93 declared_ch=0` 是**日志 UB**：`src/platform/vita/avc_probe_audio.c:226-237` 格式串含 7 个转换符（含 `declared_ch=%u`）但只传 6 个实参，`audio_log`(同文件:51) 无 `format(printf)` 属性故静默越界读；前 6 个字段顺序正确仍可信，第 7 个是垃圾值。`native_aac.c:493` 的同类行实参个数正确，无此问题。
- stage=6 唯一来源 `native_aac.c:318-334 created_decoder_supported()`：仅 `ctrl.maxEsSize>1536`、`maxPcmSize>8192`、`wordLength!=16` 三选一；**这三项 Create 后回读值从未记录**，无法断定是哪一个。反向可证：`UNSUPPORTED/STAGE_VALIDATE_DECODER` 只在 Create 成功分支之后可达（`native_aac.c:466-512`），故 Create 必返回 ≥0；`:92` 的 `decoder_created=0/library_owner=0` 是 `release_locked()`(`native_aac.c:150-175`) 清理后置零，`module_state=0` 是调用前快照，**均非“调用失败”证据**。
- 端口正常：`:89` `AUDIO open … rc=7`（7 是端口号，audioout.h:89）、`:90 setconfig rc=0`、`:95 audio_available=0 port_open=1`。首个解码：`:112` `DECODE … au=0 … numOut=0`；首个输出：`:121` `au=2 … numOut=1` + `:122 OUT meta … pts=00000000:00000000`。

**2) 前 8 帧 copy/draw/finish/latch/total（log:161,178,195,212,229,246,263,280）**
513/595/2658/9496/13276；29/144/2098/410/2696；28/138/2086/16707/18973；27/140/2101/16586/18869；28/142/2082/13753/16018；28/141/2114/16055/18353；27/140/2096/16017/18294；28/139/2078/408/2668（µs）。
512 帧聚合 `:7884`：copy 16000(31) draw 72643(141) finish 1093329(2135) latch 6248414(12203) total 7438059(14527)；`:7887` `avg_video_decode_us=2444 avg_present_us=14546 late_frames=2 worst_late_us=13306 audio_blocks=0 audio_aus=0`。direct 路径**实际启用**：523/523 `path=direct_texture staging_copy_bytes=0`，`copied_staging` 出现 0 次，`:124 hold=process_lifetime`，`:8037 staging_copy_bytes=0`。

**3) 计时边界**（`avc_probe_video.c:1698-1803`）
copy 窗 = `avc_direct_texture` + 2 条 `avc_vlog`；draw 窗 = `avc_scene_draw` + begin/end-scene 日志；finish 窗 = `sceGxmFinish` 单独累加；latch 窗 = `avc_publish`（`sceDisplaySetFrameBuf`+**`sceDisplayWaitSetFrameBuf()`**+get，`avc_probe_video.c:1608-1626`）→ **latch 12.2 ms 是 vblank 等待，不是探针开销**；`PLAY gpu-finish` 行落在四段之外。四段和与 total 差 14 µs（frame1）。真正的 `sceIoWrite` 在 `avc_probe_main.c:1805-1813 feed_one()` 每 AU 一次、flush 于 present 之后，**在全部四段与 total 之外**。总账：elapsed 17 077 682 µs vs present 7.448 s(43.6%)+decode 1.252 s(7.3%)+wait 3.200 s(18.7%)+audio 1.2 ms → **残差 ≈5.25 s（30.7%，≈10.3 ms/帧）量不出来**（日志格式化/写盘、store 读、AVAIL、OUT meta 解析、1535 项线性 tag 查找）。故“copy 是主因”不成立（16 ms/7.44 s）。

**4) 零拷贝生命周期（风险，不改）**
payload `0x71101000` 映射 READ 至进程退出，唯一 Unmap 点在 `avc_probe_video.c:1911`；但 out0 memblock 由 `case_cleanup→block_release→sceKernelFreeMemBlock`（`avc_probe_main.c:1865-1931,2326-2332`）先释放，`avc_probe_video_shutdown` 在 `avc_probe_main.c:2491` 才 Unmap → **释放后 Unmap 已释放 memblock 的顺序缺陷**（源码 1905-1908 注释自认 payload may already be gone）。本次日志 **未触发**：`CLEAN` 行 0 条，日志止于 `:8052 au=525`，属手动退出。

**5) 音频时钟 / PTS / 单线程**
`avc_probe_audio.c:464` `written_samples += PORT_SAMPLES` 紧跟 `sceAudioOutOutput` 成功，`:475` 自承 `latency_claim=none`，未减 1024 样本(≈21.3 ms)端口延迟 → **写样本≠已播时钟**；`avc_probe_main.c:1371-1377` 一旦 audio 可用即令 `wait_us=0` → 潜在系统性超前。**未触发**（`written_samples=0` 全部 523 帧、`audio_blocks=0`）。PTS：523 帧中 **240 帧 pts_us 回退，最大回退 66 734 µs**（如 `:265 pts_us=266934` → `:282 pts_us=200200`）；而 deadline 按排序表累加（`avc_probe_main.c:533-590 preview_hold_us`），`:13` 却声明 `order=sorted_source_pts`，实际按解码序显示 → **已触发的抖动**，`:2949/:2968` 两帧 `late_us=13306/13255` 机制上来自 present 内 vblank 等待跨过截止，具体触发点日志不可证。单线程 pump（`avc_probe_main.c:1690-1699`，同一线程先阻塞音频再 decode/present）为潜在问题，未触发。

**6) 最小下一步**
只加一处：把 `ctrl.maxEsSize/maxPcmSize/wordLength` 回读值并进 `:92` 行，补 `declared_ch` 实参并给 `audio_log` 加 `format` 属性；把 `:13`/PLAY 行的 order 标签改成 decode_order（ABС 语义不变）；用单个 span 包住 feed 尾部测那 10.3 ms 残差。不新增任何猜测性包。

## Open questions
无（本次只读诊断，未改任何文件；安全风险已直报未修）。
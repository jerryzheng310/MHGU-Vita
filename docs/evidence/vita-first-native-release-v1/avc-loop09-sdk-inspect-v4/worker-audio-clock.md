## Result
已完成 probe-only 音频时钟与 v9 预览循环改造：新增 `avc_probe_audio.[ch]`，用真实 `movie_store_read_audio_frame` + `native_aac_decode_adts` 解码，并以阻塞的公开 `sceAudioOutOutput` 1024 帧块推进 `written_us`；音频可用时视频由音频时钟节拍，不可用时回退原 source-PTS 等待。ABC 的真实 SDK 拒绝现在记为测量结果并继续下一组，预览门槛改为“所有已尝试组干净收尾 + A 组实测 PASS”，同步循环去除全帧哨兵/逐字扫描并直接交 decoder payload 给 presenter。未编译、未运行、未 git。

## Evidence

### 改动文件与编辑次数（如实）
- `src/platform/vita/avc_probe_audio.c`：新建（1 次 write）。
- `src/platform/vita/avc_probe_audio.h`：新建（1 次 write，后有 1 次注释修正；不是字面单次编辑）。
- `src/platform/vita/avc_probe_main.c`：一个逻辑变更集；由于文件大，工具上分多次 hunk 调用完成，**不是字面一次 `edit` 调用**。
- `tools/vita/build_avc_probe.py`：一个逻辑变更集；同样分多次 hunk 调用完成，**不是字面一次 `edit` 调用**。
- 未改 `avc_probe_video.c/.h`、`native_gxm.*`、`native_aac.*`、`movie_store.*`、`movie_catalog.c`、资源或生产文件。

### 关键片段（文件:行号 + 原文）
- `src/platform/vita/avc_probe_audio.h:13-24`：公开头依据
  `sceAudioOutOpenPort` line 89、`sceAudioOutReleasePort` line 98、`sceAudioOutOutput` line 110、`sceAudioOutSetConfig` line 134；明确 `audioout.h` 无 Start/Stop/Close，播放从首次 Output 开始、`Output(NULL)` 结束。
- `src/platform/vita/avc_probe_audio.c:161-199`：真实打开/配置
  `rc = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, ... 1024, 48000, SCE_AUDIO_OUT_MODE_STEREO);`
  `rc = sceAudioOutSetConfig(... 1024, 48000, ...);`
  `AUDIO start api=none reason=audioout.h_has_no_start_export ...`
- `src/platform/vita/avc_probe_audio.c:341-363`：真实读取与解码
  `movie_store_read_audio_frame(...)` → `native_aac_decode_adts(g_audio.aac, g_audio.adts, adts_bytes, &pcm, &aac_status);`
- `src/platform/vita/avc_probe_audio.c:434-450`：每块真实输出与时钟
  `rc = sceAudioOutOutput(g_audio.port, block);`，成功后 `written_samples += 1024; audio_update_written_us();`
- `src/platform/vita/avc_probe_audio.c:553-566`：clipEnd drain
  `rc = sceAudioOutOutput(g_audio.port, NULL);`，日志含 `before_us/after_us/elapsed_us/rc`。
- `src/platform/vita/avc_probe_main.c:1640`：每帧先音频
  `audio_result = avc_probe_audio_pump_until(g_source_pts[index]);`（位于 `decode_available`/`decode_call` 之前）。
- `src/platform/vita/avc_probe_main.c:1957`：同步循环审计关闭
  `PREVIEW pixel_audit=off phase=sync_loop reason=measurement_only full_sentinel_reset=0 word_scan=0 guard_kept=1 abc_audit_unchanged=1`
- `src/platform/vita/avc_probe_main.c:2220`：clipEnd 音频收尾
  `AvcProbeAudioResult audio_result = avc_probe_audio_finish();`
- `src/platform/vita/avc_probe_main.c:2643-2652`：新门槛
  `gate_inputs=attempted=%u clean=%u case_a_pass=%d stop_all=%d retained=%d required_attempted=3 required_clean=all required_case_a=PASS`，条件为 `g_cases_run==3 && g_cases_clean==g_cases_run && g_case_a_pass && !g_stop_all && !retained`。
- `src/platform/vita/avc_probe_main.c:1455`：SDK 拒绝记为测量结果
  `DECODE sdk-rejected ... rc_nonzero=1 rc=0x%08X local_unsafe=0 measure_result=1 continue_next=1`
- `src/platform/vita/avc_probe_main.c:96`：`#define PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v9.log"`
- `tools/vita/build_avc_probe.py:66-67`：`PROBE_NAME = "mhgu-avc-abi-probe-v9"`、`PROBE_VPK_NAME = "MHGU-AVC-LoopProbe09.vpk"`
- `tools/vita/build_avc_probe.py:80-92`：源列表加入 `avc_probe_audio.c` 与运行所需的 `native_aac.c`，对象名 `avc_probe_audio.o`、`native_aac.o`。
- `tools/vita/build_avc_probe.py:107-111`：stub 列表加入 `libSceAudiodec_stub.a`、`libSceAudio_stub.a`。

### 静态核对
- `grep -n sceAudioOut .../audioout.h` → 89/98/110/134/163 行与头声明一致。
- `nm -g --defined-only .../libSceAudio_stub.a` → `sceAudioOutOpenPort/Output/ReleasePort/SetConfig` 均存在。
- `nm -g --defined-only .../libSceAudiodec_stub.a` → `InitLibrary/CreateDecoder/Decode/ClearContext/DeleteDecoder/TermLibrary` 均存在。
- `grep -c` 核对所有 `avc_probe_audio_*` 在 main 中均有调用；无残留 `mhgu-avc-abi-probe-v8`、`audio=not_connected`、`audio_sync=none`。
- 未编译、未链接、未运行、未生成 VPK、未执行 git。

### 逐条验收自评
- **A ✅**：`g_case_plans`、`PROBE_AU_MAX`、expected tag 构建、cap、zero-AU、Stop 预算、`meas_add/meas_finish` 计数与判定未改。
- **B ✅**：Init/Query/Create/Decode/Stop/AvailableSize 的真实非零 rc 均走 `sdk-rejected`/`CASE sdk-reject` → cleanup → 下一组；本地/日志/所有权/守卫异常仍 `stop_all`。
- **C ✅**：门槛为 `g_cases_clean==g_cases_run && g_case_a_pass && !stop_all && !retained`，并输出 `gate_inputs=...`。
- **D ✅**：preview 下 `slot_prepare(...,0)` 跳过 2MB payload 哨兵重置，跳过 `slot_scan`；每轮记录 `pixel_audit=off phase=sync_loop reason=measurement_only`；ABC 仍全量 reset/scan；`avc_probe_video_present(slot->payload, ...)` 直接交 payload，presenter 未改。
- **E ✅**：feed 中先以 `g_source_pts[index]` 调 `avc_probe_audio_pump_until`，再到 `decode_available/decode_call`；`written_us >= source_pts - 21333` 即停止补音频，时钟不回退；不可用时 `wait_us=requested_wait_us` 并记录 `sync=none reason=audio_unavailable`。
- **F ✅**：clipEnd 后 `avc_probe_audio_finish` 继续解码/输出剩余 AU，`Output(NULL)` drain，记录前后时间/rc；START 取消走 `avc_probe_audio_cancel`，不 drain、不报完成，owner 保留到进程退出。
- **G ✅**：`PREVIEW timing` 每 64 帧一行，`PREVIEW timing-summary` 循环结束一行；含 `audio_output_us/video_decode_us/present_us`、`late_frames`、`worst_late_us`、`clock_diff_max_us`，均带 `sync_claim=none fps_claim=none`。
- **H ✅**：main/日志 v9；builder ELF 名 v9、VPK 名 `MHGU-AVC-LoopProbe09.vpk`、源/stub 已加。唯一偏差：SDK 无 `libSceAudioOut_stub.a`，实际用 `libSceAudio_stub.a`。
- **音频 1 ✅**：仅公开 `psp2/audioout.h`，1024/48000/STEREO，SetConfig，阻塞 Output 当钟，`Output(NULL)` drain，`ReleasePort` 为实际 close；`GetRestSample` 未用。
- **音频 2 ✅**：每步真实 rc 入日志；失败 `audio_available=0`，已获取的 port/AAC 对象保留到进程退出；成功不提前 close。
- **音频 3 ✅（带 API 事实偏差）**：真实 store 读取 + 真实 `native_aac_decode_adts` + 实际 `pcm.bytes`；0 PCM 继续下一 AU，不合成、不改时长、非 1024 倍数拒绝而非猜测；日志含 au/pts/pcm_bytes。
- **音频 4 ✅**：`written_samples*1000000/48000`，与音频 AU 源 PTS 并列；明确 `latency_claim=none`。

### 显式列出未做的事
- 未编译、未链接、未运行、未实机验证、未生成 VPK、未 git。
- 未修改 presenter、`avc_probe_video.*`、`native_gxm.*`、`native_aac.*`、`movie_store.*`、`movie_catalog.c`、几何/视口/发布闩锁或任何生产/已验收图形文件。
- 未新增探针变体，未做 CPU 软件渲染、合成帧或静音。
- 未调用不存在的 `sceAudioOutStart/Stop/Close`；未使用不存在的 `libSceAudioOut_stub.a`。
- 未把 `movie_store_read_audio_frame` 当作“裸 AAC 不含 ADTS 头”；实际该 API 返回完整 ADTS 帧，`native_aac_decode_adts` 正好接收它（未重建/剥离头）。
- 未声明/验证硬件延迟、fps 或同步精度。
- 未做到 main/builder 字面“一次 edit 工具调用”；只保证同一基线快照上的一个逻辑变更集。

## Open questions
无。两个实际 SDK 事实已按头文件实现并在 residual risks 中列明：本 SDK 无 `libSceAudioOut_stub.a`，且 `movie_store_read_audio_frame` 返回完整 ADTS 帧而非无头裸 AAC。
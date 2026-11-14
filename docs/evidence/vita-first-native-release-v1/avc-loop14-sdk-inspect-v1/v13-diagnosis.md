## Result
音频不是解码失败：`sceAudioOutOutput` 返回正数 1024（=提交块长）被 `rc != 0` 误判为失败，stage13 就是 OUTPUT，result4=ERR_SDK，native=0x400。视频 late256 是"到点后才呈现"的相位伪影（late 在 present 之后计时，late≈present 8.0ms），不是吞吐不足。

## Evidence
音频：log:129 `err_stage=13 err_result=4 err_native=0x00000400 written_samples=0 loop_aus=1 failed=1`，frame 0..256 恒同（178,196…362）。`avc_probe_audio.h:110` `STAGE_OUTPUT = 13`，`:91` `ERR_SDK = 4`。`avc_probe_audio.c:364` 仅 `if (rc == 0)` 累加 written_samples；`:378-380` `if (rc != 0) { audio_worker_error(AVC_PROBE_AUDIO_STAGE_OUTPUT, AVC_PROBE_AUDIO_ERR_SDK, rc, 0, NULL); goto worker_done; }` → 计数停 0；`:485/:549` 端口 len=1024（log:87 `len=1024`），0x400=1024 恰等于块长。SDK `audioout.h:106` `@return 0 on success, < 0 on error.`（`sceAudioOutOutput` :110），同头 :161 对 GetRestSample 写"Number of samples"——正返回惯例存在但 Output 未文档化，故 header 写 0 不足以推出正数即失败。client 证据不足：`wiliwili-ffmpeg.patch` 内 `sceAudioOut` 出现 0 次（只接 sceAudiodec），不能据它定语义。

最小安全方案（本次只读未改）：失败判据改 `rc < 0`，累加/锚点判据改 `rc >= 0`；另存 `output_rc_positive` 与原值、标 `semantics=undocumented_positive no_playback_claim=1`；drain（`audio.c:412-419`）同改。修好也不能声称出声：log:382-385 `preview-START-cancel`、`audio_written_samples=0`。

调度：`main.c:1626` 先 `avc_probe_video_wait()` 到 target，再 `:1653 avc_probe_video_present()`，`:1665` 才记 late。log:170 `late_us=58294 wait_us=21 requested_us=0 present_us=16161`；log:361 `avg_decode_us=2507 avg_present_us=8034 avg_wait_us=19028 late_frames=256 worst_late_us=58294 feed_wall_us=8478128`；target 66578822243→66578855610=33367us，8.478s/256=33.13ms≈source。log:366 `avg_draw_us=120 avg_finish_us=2137 avg_latch_us=5759 avg_total_us=8025` → late≈present+等待余量。抖动源：`avc_probe_video.c:1998` sceKernelDelayThread 切片；present 内 `:899` WaitSetFrameBuf、`:926` WaitVblankStartMulti(1)（首帧 latch 10–12ms→稳态 5.7ms）。

策略：不动帧顺序，把目标改为呈现目标 `target_us - present_budget`（滚动 avg_total 8025，下限 0）并记录 adjusted_target，先验证 late→~0；vblank 锁存属 buffer 归属问题，证据不足暂不改。`main.c:1647-1652` 说明 present 后才把同一 payload 交给下一 AU，decode 无法与 present 重叠（现 decode 2.5ms 已被 wait 吸收）。

未证实：PTS↔像素（`main.c:77/1112` tag=floor(pts*9/100)，log `tag_order=unverified_for_pixels`）、vblank 对齐、播放延迟（`anchor_diff_valid_frames=0`，`clock_origin=monotonic_wall_fallback`），故禁止按 tag 重排。

## Open questions
none
## Review

- Correct: `avc_probe_main.c:1406-1714` 复用原 `case_run/feed_one/stop_drain/case_cleanup`；每个 preview loop 各自 `sceVideodecInitLibrary/CreateDecoder/DeleteDecoder/TermLibrary`，cancel 路径立即 `case_cleanup` 且无重试；out buffer 仅 cleanup 释放，present 先 copy+GPU finish（`main.c:978-1013`），下一次 `decode_call` 才 `slot_prepare` 重置 sentinel。ABC 矩阵、expected_build 语义、guard、Stop、PTS gate 未改（新增只有 `g_source_pts[i]=us`、局部 `meta_mismatch`）；`g_cases_*` 只在 `main.c:2015-2022` 计数，preview 不污染；`meas.used[]` 属每 case 的 `rt.meas`，每 loop memset（`main.c:1579`），无跨 loop multiset 残留；`main.c:2037` 门控为 `g_cases_run==3 && !g_stop_all && !any_retained()`，真实 fail 保留。节拍只用真实 source PTS：tag 精确匹配取 `g_source_pts[i]`，未知 fallback 到 `g_source_pts_sorted[ordinal]` 并显式 `native_tag_unproven=1/no_sync_claim=1`；尾帧 hold 到 `g_clip_duration_us`；stop budget=8 计入 integrity；START 走 `CASE_PREVIEW_CANCEL=3/outcome=0`，不记 SDK 失败、不产生 1535 PASS。`rt_fatal_trace` 与 `rt.h:21` 精确一致（void(void) noreturn，置 stop_all、exit 2、无 ngx_query）。builder diff：6 TU、libpthread+9 stubs、无 whole-archive/AOT archive/interp/其他 runtime TU（仅 `-I src/aot/include`）；`avc_probe_video.h` 仅 API。
- Finding: P1 `src/platform/vita/avc_probe_main.c:1729-1736` 门控日志后未复查 `g_stop_all`：
  `1735 g_preview_attempted = 1;`
  `1736 rc = avc_probe_video_start(preview_video_log);`
  该 log 写失败会经 `log_write→log_fail_stop`（`main.c:247-257`）置 `g_stop_all=1`，但仍启动 GXM/scanout/ctrl，违反“日志错误后停止新操作”。最小 patch（插在 1735 前）：
  ```c
  if (g_stop_all) {
      return 2;
  }
  ```
  （`main` 已有 outcome 2→overall 2 映射；可选在 1745 后、1746 `sceCtrlSetSamplingMode` 前同样早退并 finish/shutdown。）
- P2 `main.c:1751/1807` 把 ctrl rc 写进 `g_preview_gpu_rc`，SUMMARY 的 `gpu_rc` 可能显示 ctrl 错误码；该字段应只保存 `avc_probe_video_last_rc()`。
- P2 节拍口径：`main.c:1012` 的 hold 在 present（`avc_probe_video.c:863→298` 阻塞等 vblank）之后整段睡，日志 `hold_us` 是请求的 source-PTS 间隔而非实测帧间隔，不能当 real-time/同步证据（日志已写 `audio_sync=none`）。
- P2 `main.c:416-419`：clip_duration≤max source PTS 时尾帧 hold 静默为 0（`movie_store.c:390` 只保证 duration>0），日志同时打印两者可辨；不产生 fake frame。
- Merge verdict: BLOCK（仅上述一处 P1，补 3 行即解除）。未重跑 compile/PSV；父的 6TU link rc0 与实机验收不在本 review 内，sourceSHA 取 summary.json。
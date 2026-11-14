## Result
PASS（只读静态审查，未发现可达错误）。v14 五项验收均满足；`PLAY slot` 未超 video `avc_vlog` 640B：格式字面 408B，其中 `%u×9/%d×4/%llu×5/%s×1/%.3f×1` 占位符共 52B，按 uint32=10 位、uint64=20 位、mode≤24、rate≤7 的最坏值 225B，格式化后最大 408−52+225=581B（+NUL 582≤640）；movie05 正常值约 450–500B，尾部 source/nominal 不会截断，无需拆行。

## Evidence
- 音频：`avc_probe_audio.h:91-96` 1024 samples/4096B；`avc_probe_audio.c:400-445` rc>=0 才计数、rc<0 才 error（:441），drain `:471-487` 同策略（:484），`last_output_rc`/`drain_rc` 原值保留；`audio_pcm_scan` :129-160 按字节、`i+1<bytes`，无越界；累加/快照均在 g_lock（:1025-1032）；日志明确 `positive_is_playback=0`（:964-972）。
- 视频：`avc_probe_video.c:1757-1777` memset timing，core 内 Draw/EndScene/Finish（:922）后才返回；timed entry :2285-2291 先 core 再 slot wait；`avc_publish` :945-1040 SetFrameBuf→WaitSetFrameBuf→GetFrameBuf 验证 latch；cadence :1970-2010 首次 verified latch 锁 ref_vcount/source；slot wait :2040-2216 模差、current+1 miss、WaitVblankStartMulti、wall fallback、cancel poll；cancel :2293-2311 在 publish/frames++ 前。
- main：`avc_probe_main.c:1673-1690` CANCELLED→publish=0、frame 不变；cleanup :2258-2300 先 `release_payload`（finish+unmap）再 block_release；:2204-2215 先 audio cancel，正常路径 :2689 audio finish/join；:2413-2438 日志占位符 20/20。

## Open questions
未覆盖：`AUDIO snapshot-v14` 主日志逐参数、`avc_frame_idx_logged` 实现、`frame_pts` 到 presentation table 的赋值链未逐行展开；`avc_vlog` 若在 640B 内另有 >58B 前缀，仅在绝对上界会截尾（movie05 正常值安全）；`worker_running=0` 但未 join 的退出窗口存在 pthread 资源泄漏风险，无线程并发 UAF。未 build/device 运行；另披露一次只读 `ls` 目录列举（无修改/构建/测试）。
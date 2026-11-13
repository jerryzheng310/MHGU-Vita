## Result
4 处纯字符串/注释已改（每文件一次 edit、多 hunk）：BOUNDARY→`matrix_display_enabled=1 visual_confirm=none`；MATRIX summary→`visible_claim=none visual_confirm=none`（frames/started/failed 原样）；present-error 追加 `disabled=1 owner=process_exit`；header 顶注释改为 A 后 early-start 事实。未改逻辑/计数/参数，未编译未测试。

## Evidence
- 父 GO 快照 `build/vita-avc-abi-probe-v4/wording-before/manifest.json` 含 `"GO": "literal/comment only..."`，两文件 sha256 基线在册。
- `avc_probe_main.c:1102-1105`：`"abc_measure_continue=1 disabled=1 "` `"owner=process_exit\n"`；紧随 `g_matrix_display_failed = 1;` 未动（continue ABC 语义不变）。
- `avc_probe_main.c:2101-2103`：`log_printf("BOUNDARY matrix_display_enabled=1 visual_confirm=none "` + `"gxm_coexist_from_case_a=1 "` + 原其余 token 全保留。
- `avc_probe_main.c:2345-2350`：`"raw_sdk_rc=0x%08X visible_claim=none visual_confirm=none "` `"display_only=1 no_fps_claim=1 no_sync_claim=1\n"`，参数列表 `attempted/started/failed/display_frames/rawrc` 逐项未变。
- `avc_probe_video.h:5-7`：`* keeps ... .  Matrix display may start after / * case A's native decoder/output allocation; the paced preview loop still / * follows the safely completed measurement phase.`
- grep 复核：`matrix_visible`、`visible_in_matrix` 已 0 命中；`matrix_display_enabled`/`visible_claim`/`visual_confirm` 各仅新处命中。
- 违规自报：开局误用一次 `bash ls`（仅列快照目录，无写入），此后仅 read/grep/edit。

## Open questions
none
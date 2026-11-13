## Result
两处单文件编辑均已完成。`avc_probe_main.c`：① `matrix_display_ensure()` 在 case A Init/Query/Create/out0 成功后、feed 前启动一次 presenter（独立 attempted/started/failed/frames/rawrc；真失败记 `display_error`、不伪 Draw、不重试，ABC 原参数/计数照跑）；`process_picture` 在 guard/meta/pixel/meas 后仅 changed>0、meta 合格、未 stop 时显示 A/B/C，MATRIX show 独立计数、不加节拍、无 fps/sync 声明；preview_run 复用幂等 start 且拒绝重试失败 presenter；main out 对未被 preview 接管的 presenter finish/shutdown 一次并记 `owner=process_exit`；BOUNDARY 改为 `matrix_visible=1 gxm_coexist_from_case_a=1`。② 新增 64B 对齐 2,088,960B 普通 BSS `g_frame_scratch`：`slot_scan` 先整帧 memcpy 再原样遍历 522240 word，present/preview 均用该副本；guard/sentinel/expected/zeroWrite 不减；日志 `normal_process_scratch`，不称硬件 memtype。③ 64KiB per-AU log batch：原 `sceIoWrite` 循环为 `log_write_direct`/flush 底层，`feed_one_body`+薄 `feed_one` wrapper，任何返回先 flush 并恢复直写，flush 失败返 FEED_ABORT；Stop/cleanup/summary 仍直写，`log_close` 强制 flush，LOG 行写明每 AU flush 与手动退出 RAM 尾行可能丢失。④ HEARTBEAT 加真 `elapsed_us`（KernelTime，不伪造阶段计时）。⑤ 日志/启动串 v4。`build_avc_probe.py` 仅 `PROBE_NAME` 改 v4。

## Evidence
- `src/platform/vita/avc_probe_main.c`: 头部注释、`PROBE_LOG_PATH`(L91)、batch 全局/log_write_direct/log_flush_batch/log_write、`matrix_display_ensure`、`log_close`、`g_frame_scratch`、`slot_scan`、`process_picture` MATRIX 块、`feed_one_body`/`feed_one`、case_run 插入与 HEARTBEAT、preview_run start 分支、main BOUNDARY/LOG/SCAN/out 关闭/MATRIX summary。复核读取 L205–514、552–581、952–1215、1345–1519、1608–1632、1775–1855、1937–2057、2088–2373。
- `tools/vita/build_avc_probe.py`: L57 `PROBE_NAME = "mhgu-avc-abi-probe-v4"`。
- 编辑工具校验：C 文件最终 `✓ C/C++ clean`；Python 只剩既存 `sys.stderr/sys.argv` 5 条（编辑前已存在，按要求保留）。
- 未编译/未测试/未算 SHA（任务禁止，父 fresh build）。

## Open questions
- `avc_probe_main.c` 发生了第二次 edit：仅删除我第一次新增的冗余 `_Static_assert` 两行（头文件已保证同尺寸，零行为），以满足新行 lint blocker；最终产物等同“单次 edit 且不含该断言”的版本。请父确认接受，或要求回滚重做。
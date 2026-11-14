## Result
已按 v10 GO 完成两文件改动：同步循环（真实 GXM + AudioOut）在 `expected_build()` 成功后、ABC 之前启动且只播一个完整 clip，ABC 随后纯测量并在 phase 转换处一次性记录 `matrix_display=off`；前 8 帧逐帧记录 audio_output/video_decode/present、源 PTS 与 written_us，版本/日志路径/builder 名称升到 v10。唯一必要的门控调整是 `preview_run()` 原先要求“本轮 ABC 全部 clean + case A pass”（preview 先行时不可能成立），改为记录 `case_a_evidence=v8_device_pass`，ABC 自身的 cap/zero-AU/Stop 预算/计数/判定/清理未改。按任务要求未编译、未运行、未使用 git，以下为静态验证与残留风险。

## Evidence

### 改动清单（每文件 hunk 次数）
- `src/platform/vita/avc_probe_main.c`：**18 个 unified-diff hunk**，同一逻辑变更集（多次定向编辑完成），新增 153 行 / 删除 94 行。
- `tools/vita/build_avc_probe.py`：**1 个 hunk**（仅两行版本常量，66-67 行）。

主要 hunk 分组：
1. 顶部 v10 阶段说明 + v9/v8 实机事实注释（12-39）
2. 日志路径 v10（103）
3. phase/逐帧计时全局量（292-301）
4. presenter 启动注释更新（433-441）
5. ABC 显示路径加 `!g_phase_abc` 门控（1239-1246）
6. preview present 逐帧计时（1314-1325）
7. 前 8 帧逐帧计时日志（1386-1398）
8. decode 逐帧计时（1476-1478）
9. audio pump 逐帧计时（1674-1683）
10. `matrix_display_ensure` 调用点 phase 判定（2162-2170）
11. `preview_run` 门控改为 v8 历史证据 + 当前轮计数仅记录（2352-2367）
12. `PREVIEW start mode=sync_loop_first_one_clip`（2421）
13. 单 clip 播完后 break + clip-complete 日志（2453-2475）
14. PREVIEW stop 增加 `cancelled=1`（2500-2516）
15. main 声明/版本/BOUNDARY（2549-2565）
16. preview 调用 + PHASE/MATRIX off（2671-2690）
17. overall 折叠保留旧映射（2723-2733）
18. 删除旧“ABC 完成后 preview gate”整块（2632 起旧文）

### 关键片段（文件:行号 + 原文）
`src/platform/vita/avc_probe_main.c:2674-2690`
```c
    log_printf("PHASE phase_order=sync_loop_first_abc_after "
               "case_a_evidence=v8_device_pass display=sync_loop_only "
               "abc=measure_only v9_device_stop=case_a_frame_285_user_exited "
               "v9_case_a_approx_ms_per_frame=83 "
               "v9_log_missing=AUDIO_gate_PREVIEW_SUMMARY "
               "v8_case_a_cap1_device=PASS expected1535=output1535 "
               "normal1533 stop2 no_duplicate_missing=1\n");
    preview_outcome = preview_run(store);
    g_phase_abc = 1;
    log_printf("PHASE sync_loop_done outcome=%d cancelled=%d "
               "next=abc_measure display=off abc_display=measure_only "
               "cancel_continues_abc=1\n",
               preview_outcome, g_preview_cancel);
    log_printf("MATRIX matrix_display=off phase=abc "
               "reason=display_only_in_sync_loop "
               "presenter=off_no_abc_present no_fake_draw=1 "
               "abc_measure_only=1\n");
```

`src/platform/vita/avc_probe_main.c:2352-2367`
```c
    /* v10 phase order: the sync loop no longer waits for the current run's
     * ABC gate.  Case A cap=1 already passed on device in v8 (expected 1535 =
     * output 1535, normal 1533 + stop 2, no duplicate/missing), so the gate
     * evidence is historical and the current-run ABC counters are logged only
     * as information.  ABC content, gates and verdicts remain untouched. */
    log_printf("PREVIEW gate phase_order=sync_loop_first_abc_after "
               "case_a_evidence=v8_device_pass "
               "gate_inputs=attempted=%u clean=%u current_case_a_pass=%d "
               "stop_all=%d retained=%d pass=%u measure_fail=%u abort=%u "
               "required_before_sync_loop=none "
               "abc_measure_fail_preserved=%d\n",
               (unsigned int)g_cases_run, (unsigned int)g_cases_clean,
               g_case_a_pass, g_stop_all, any_retained(),
               (unsigned int)g_cases_pass, (unsigned int)g_cases_fail,
               (unsigned int)g_cases_abort,
               g_cases_fail != 0u ? 1 : 0);
    if (g_stop_all) {
        return 2;
    }
```

`src/platform/vita/avc_probe_main.c:2453-2475`
```c
        g_preview_loops++;
        log_printf("PREVIEW loop-complete loops=%u frames=%u tagged=%u "
                   "fallback=%u next=abc_measure_one_clip_only\n",
                   (unsigned int)g_preview_loops,
                   (unsigned int)g_preview_frames,
                   (unsigned int)g_preview_tagged,
                   (unsigned int)g_preview_fallback);
        /* Exactly one complete clip: the loop's audio finish already drained
         * through sceAudioOutOutput(port, NULL) and all owners stay retained;
         * ABC measurement follows in main after this function shuts the
         * presenter down. */
        log_printf("PREVIEW clip-complete loops=%u frames=%u expected=%u "
                   "tagged=%u fallback=%u clip_duration_us=%llu "
                   "audio_written_us=%llu owner_retained=1 "
                   "next=abc_measure display=off\n",
                   (unsigned int)g_preview_loops,
                   (unsigned int)g_preview_frames,
                   (unsigned int)g_expected_count,
                   (unsigned int)g_preview_tagged,
                   (unsigned int)g_preview_fallback,
                   (unsigned long long)g_clip_duration_us,
                   (unsigned long long)avc_probe_audio_written_us());
        break;
    }
```

`src/platform/vita/avc_probe_main.c:2162-2170`
```c
    /* Original Init/Query/Create/out0 allocation order is untouched.  Display
     * is owned only by the sync loop now: main sets g_phase_abc after the one
     * preview clip, so ABC never calls this ensure path and the single
     * matrix_display=off line is logged at that phase transition in main. */
    if (!plan->preview) {
        if (!g_phase_abc) {
            (void)matrix_display_ensure("case-out-ready");
        }
    }
```

`src/platform/vita/avc_probe_main.c:1386-1398`
```c
        if (g_preview_ordinal <= 8u) {
            log_printf("PREVIEW timing-frame frame=%u au=%u "
                       "audio_output_us=%llu video_decode_us=%llu "
                       "present_us=%llu pts_us=%llu written_us=%llu "
                       "sync_claim=none fps_claim=none\n",
                       (unsigned int)g_preview_ordinal,
                       (unsigned int)au_index,
                       (unsigned long long)g_preview_frame_audio_us,
                       (unsigned long long)g_preview_frame_decode_us,
                       (unsigned long long)g_preview_frame_present_us,
                       (unsigned long long)frame_pts,
                       (unsigned long long)audio_written_us);
        }
```

`src/platform/vita/avc_probe_main.c:2500-2504`
```c
    log_printf("PREVIEW stop outcome=%d loops=%u frames=%u tagged=%u "
               "fallback=%u cancel=%d cancelled=%d measure_fail=%d "
               "ctrl_rc=0x%08X gpu_rc=0x%08X audio_available=%d "
               "audio_written_samples=%llu audio_written_us=%llu "
               "audio_blocks=%u audio_aus=%u next=abc_measure\n",
```

`tools/vita/build_avc_probe.py:66-67`
```python
PROBE_NAME = "mhgu-avc-abi-probe-v10"
PROBE_VPK_NAME = "MHGU-AVC-LoopProbe10.vpk"
```

### 逐条验收自评
1. **preview 先行 + 必需日志**：✅ `main()` 在 `expected_build()` 成功后调用 `preview_run(store)`（2681），再进入 ABC 循环（2692）；BOUNDARY、PREVIEW gate、PHASE 三处均含 `phase_order=sync_loop_first_abc_after` 与 `case_a_evidence=v8_device_pass`。`matrix_display_ensure("preview-loop")` 与 presenter 内一次性阶梯未改，阶梯仍只在第一次 `avc_probe_video_present` 触发。
2. **单 clip 正常收尾 + START 取消**：✅ `case_run` 播完整 1535 AU 后执行 `stop_drain`、`avc_probe_audio_finish()`（内部 `sceAudioOutOutput(port, NULL)` 排空），随后 `preview_pacing_summary`、`meas_finish`、`case_cleanup`；`preview_run` 在第一个 `loop-complete` 后 `break`（2475），再 `avc_probe_video_finish()/shutdown()`，owner 保持 process-exit 语义。START 取消路径未改，取消后 `preview_outcome=0`，main 继续跑 ABC；`PREVIEW stop` 与 `PHASE sync_loop_done` 均写 `cancelled=%d`。
3. **ABC 纯测量/显示关闭**：✅ `g_phase_abc=1` 后 ABC 不再调用 `matrix_display_ensure`（2167-2169），`process_picture` 的 ABC 显示块加 `!g_phase_abc`（1246），因此不会向已 shutdown 的 presenter 调用 present；main 在 phase 转换处只打印一次 `MATRIX matrix_display=off phase=abc reason=display_only_in_sync_loop`（2687-2690）。ABC 的 cap、zero-AU、Stop 预算、expected tag 重数、计数、`meas_finish`、`case_cleanup`、`out:` 所有权路径均未改；ABC 仍各自执行 `sceVideodecInitLibrary/Query/Create`。
4. **分阶段耗时**：✅ 保留每 64 帧 `PREVIEW timing` 与循环末 `PREVIEW timing-summary`；新增前 8 帧 `PREVIEW timing-frame`，含 `audio_output_us`、`video_decode_us`、`present_us`、`pts_us`、`written_us`，并显式 `sync_claim=none fps_claim=none`。
5. **版本/路径**：✅ `PROBE_LOG_PATH=ux0:/data/mhxx/avc-abi-probe-v10.log`（103）、启动行 `mhgu-avc-abi-probe-v10`（2554）；builder 两常量已改，8 TU、stub 列表、编译/链接参数 diff 中无变化。
6. **前置条件**：✅ 见下节；未绕过或伪造任何前置条件。

### 交换顺序后仍成立的前置条件核对结论
- **`expected_build()` 必须先于 preview（硬前置）**：它填充 `g_expected_count/g_expected_tags/g_source_pts/g_source_pts_sorted`（source-before 784-877）。`case_run` 的 preview feed 循环以 `g_expected_count` 为界（现 2173），`feed_one_body` 读 `g_expected_tags[index]` 与 `g_source_pts[index]`。若 preview 早于它，feed 循环 0 次、audio 不会 pump，会伪装成“clip 播完”。因此 preview 放在 `expected_build()` 成功之后（2662-2665 → 2681），这是 catalog/store 打开后最早的**真实**可播放点，未绕过。
- **`g_clip_duration_us` 必须先于 preview**：由 `movie_store_info` 写入（2654-2659），`preview_run` 的可用性门控和 `preview_hold_us()` 尾帧保持都依赖它；已保持在其之前。
- **`preview_run()` 旧门控（source-before 2313-2319）要求 `g_cases_clean == g_cases_run && g_case_a_pass`**：在 preview 先行的新顺序下这两个值必然为 0，属于顺序交换后真实缺失的前置条件。只删除了这一个 preview 门控，改为记录 `case_a_evidence=v8_device_pass`；ABC 自己的 `g_case_a_pass` 仍由 case A 实测设置并写入 SUMMARY，没有用历史证据替代 ABC 判定。
- **`g_preview_cancel` 不会阻断 ABC**：所有 cancel 检查都在 `rt.plan->preview` 条件内，ABC 的 `case_run` 不读它；取消后 main 无条件进入 ABC 循环。
- **`g_matrix_display_started` 在 preview shutdown 后仍为 1**（main.c 的标志不会清零，presenter 内部 `g_video.started` 才清零）。若不额外门控，ABC 的 `process_picture` 会对已 shutdown 的 presenter 调 `avc_probe_video_present`（会返回 ERR_INPUT），因此在该**显示用**条件加 `!g_phase_abc`；测量代码未动。
- **`g_preview_attempted`** 继续保证 `out:` 的 matrix 兜底 shutdown 不会与 preview 自己的 `avc_probe_video_shutdown` 重复执行。
- **设备级（非代码前置）**：GXM 现在先于第一次 `sceVideodecInitLibrary` 启动，且 GXM owner 在 ABC 期间保留；代码上 `native_gxm` 不触碰 videodec、preview cleanup 会释放 DPB/out0/out1，但这一顺序未在本次任务中实机验证（v8 只证明过 case A 之后 B/C 与 GXM 共存）。

### 验证
- `diff -u build/vita-avc-abi-probe-v10/source-before/...`（非 git）：main.c `18 hunks / +153 / -94`，builder `1 hunk`，无越界文件。
- `awk` 大括号平衡：`brace_balance=0`。
- 编辑工具内置 clangd C/C++ 检查：每次编辑后 `C/C++ clean`。
- 按任务明确要求，**未编译、未运行探针、未使用 git**；无编译告警或实机日志可回传。

## Open questions
none
# LoopProbe10：先放片出声，再做纯测量（阶段顺序修正）

v9 实机（已存档 `avc-loop-psv-capture-v9/`）说明**问题不是音频**：日志停在 case A 第 285 帧（用户已退出），A 组约 **83 ms/帧**，
整份日志**没有任何 `AUDIO` / `gate` / `PREVIEW` / `SUMMARY` 行**——`sceAudioOut` 一次都没被调用。
原因是我上一版的阶段顺序：音频只在同步循环里启动，而同步循环排在 A/B/C 三组测量之后；A/B/C 又在无节拍地逐帧显示，
所以用户看到的是**测量阶段的画面**（一顿一顿），声音从未开始。**“没有声音”因此不是音频链的失败证据。**

## v10 的改动（只在 `avc_probe_main.c` + builder 版本常量）

1. **顺序**：`catalog/store` 打开成功后**立刻**跑同步循环（真实 `sceAudioOut` 时钟 + GXM 显示），**只播一个完整 clip**（≈51.25 s），
   随后才跑 A/B/C。日志 `PHASE phase_order=sync_loop_first_abc_after case_a_evidence=v8_device_pass`。
   门槛随之修正：同步循环不再要求“本轮 ABC 全 clean + A 组 PASS”（先行时不可能成立），
   改为记录 `case_a_evidence=v8_device_pass`（这是 v8 真机实测事实：预期 1535=输出 1535、normal 1533 + stop 2、无重复缺失），
   当前轮计数仅作信息打印；**ABC 自身的 cap、zero-AU、Stop 预算、计数、判定与清理一字未改**。
2. **ABC 变纯测量**：显示由 `g_phase_abc` 门控关闭，日志 `matrix_display=off phase=abc reason=display_only_in_sync_loop`；
   ABC 仍保留全帧哨兵重置与 522240 字扫描（`slot_prepare(full_sentinel=1)` + `slot_scan`），
   只有同步循环保留守卫 canary 与元数据检查而关掉全帧扫描。
3. **成本可见**：循环**前 8 帧逐帧**打印 `audio_output / video_decode / present` 各自 us，加上本帧源 PTS 与 `written_us`；
   之后每 64 帧与循环末汇总。仍不声明 fps 或同步精度。
4. 版本 `mhgu-avc-abi-probe-v10`，日志 **`ux0:/data/mhxx/avc-abi-probe-v10.log`**，builder 仅两行版本常量变化。

## 交付与验收边界

- 程序：`build/vita-vpk/avc-loop-probe-v10/MHGU-AVC-LoopProbe10.vpk`；**资源包不变、无需重传**。
- 8 个 TU 严格 SDK 编译／链接全部 rc0、零 warning；`avc_probe_main.c` 主 LSP 0 错误
  （保留一条 auxiliary information：`O_WRONLY` 被当作 `wrongly` 的拼写提示，不改合法 POSIX 写法）。
- 冻结文件未动：`avc_probe_video.c/.h`、`avc_probe_audio.c/.h`、`native_gxm.*`、`native_aac.*`、`movie_store.*`、`movie_catalog.c`、
  已验收图形源与 GXP 字节 SHA 全部一致；SFO 仅 TITLE/STITLE 改变，TITLE_ID 仍 `MHGU00071`。
- 子代理如实回报：`avc_probe_main.c` 为**一个逻辑变更集、18 个 hunk 的多次定向编辑**，记为偏差保留，不重归类为合规单次编辑；
  builder 为单 hunk 合规。
- **不是**流畅度／音画同步／颜色方向／排空／CG／菜单／可玩首版验收：以你真机看与听为准。
- 先看这几段：前 8 帧逐帧耗时、`AUDIO au-done ... source_delta_us=`、`PREVIEW clip-complete`／`PREVIEW stop`、
  其后的 `PHASE sync_loop_done` 与 ABC `MEASURE ... verdict=`。

## Result
唯一 GPU 实参变更：`gs_calibration_pre_present` 内 `sceGxmTransferFill(green, SCE_GXM_TRANSFER_FORMAT_RAW32, ...)` → `SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR`（SDK 0x00060000）；其余实参（FF00FF00、x896 y0 32x32、stride3840、NULL/0/NULL）与 Fill/Finish 错误处理、disable/pending、发布前时序、ownership、probe、UB snapshot 全未动。所有 `sceGxmTransferCopy` 仍为 RAW32（文件内 5 处 RAW32 全属 Copy/注释）。三文件各一次 edit 调用（c 3 hunk、h 1 hunk、aot 2 hunk），未重试、未回滚、未构建/测试。改后 SHA 见 Evidence。不声称 ABGR 已在 PSV 成功。

## Evidence
diff（对 manifest 快照）仅含预期 hunk：
- `src/platform/vita/gxm_scene.c:2893` `fill_rc = sceGxmTransferFill(green, SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, back_base, x, y, w, h, (int32_t)(GS_W*4u), NULL, 0u, NULL);`（11 实参，与 SDK `gxm.h:1897` 一致）
- `gxm_scene.c:2901-2906` 日志新增 `format=U8U8U8U8_ABGR/0x%08x (requested)`，实参为 `(unsigned)SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR`；实测格式化结果 `...format=U8U8U8U8_ABGR/0x00060000 (requested) base=61100000 draw=0 x=896 y=0 32x32 stride=3840 (back only)`，长度 175 < gs_log 缓冲区 192（`gxm_scene.c:399`），frame 取 UINT_MAX+finish 满 8 位 hex 的极端仍为 191，不截断。
- Copy 未变：`gxm_scene.c:2793-2797`（9 窗 probe）、`2961-2965`（calib readback）两处 `sceGxmTransferCopy` 参数与 RAW32 原样。
- 注释：`gxm_scene.c:174-188` v61 段、`2857-2873` helper 注释（typed ABGR 填充 + Copy raw32 字视图，v60 RAW32 拒收保留为失败）、`gxm_scene.h:270-277` v61 段（无 ABI 变化）、`aot_main.c:1` v61 首行、`184` 启动 stamp v61、`187-188` 新增行 `v61 typed ABGR8888 GPU fill; readback remains RAW32; v60 RAW32 request rejected; not original UI/game acceptance`。
- 编辑后 SHA/字节：
  - gxm_scene.c `6706038d1c61fa99019c2d43e37841f91dd8ce8b32dbe0bb5a314acdbe1ba383` 198398 B
  - gxm_scene.h `bf9844d86a6db24ff2d44dbef28c5187260316e6c066ce6087aafb85fe64cddf` 18889 B
  - aot_main.c `38213906e69b9e058af0d1a196190862fb60c5d3ec241c0f114fdbd8250d81e1` 11088 B
- SDK 校验：`/usr/local/vitasdk/arm-vita-eabi/include/psp2/gxm.h:1065 SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR = 0x00060000u`；`28 SCE_GXM_ERROR_UNSUPPORTED = 0x805B0009`；表面实为 `SCE_GXM_COLOR_FORMAT_A8B8G8R8`（`gxm_scene.c:3913`）。
- 未运行验证（禁构建/测试）；仅编辑器静态检查回报 C/C++ clean。

仅报告不执行的想法：若 v61 仍 rc=805b0009，下一步可测 Fill+`SCE_GXM_TRANSFER_FRAGMENT_SYNC` 或改走 typed→typed Copy 路径；gs_log 192B 缓冲在理论上限已贴近。

## Open questions
none
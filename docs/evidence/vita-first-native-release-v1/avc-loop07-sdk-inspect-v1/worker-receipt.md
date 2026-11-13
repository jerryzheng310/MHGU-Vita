## Result
present 内新增一次性 4-variant 阶梯：helper `avc_scene_draw(draw, tex_mode, trace, &stage, &end_rc)` 跑完整 scene；V1=strided/staging，V2=跳过纹理 init/filter 且不调 SetFragmentTexture，V3=InitLinear(staging,mip=1)，V4=InitLinearStrided(另一 2MiB scanout)。仅 V1/V3 rc0 采纳并写 `tex_variant` 复用；V2/V4 成功也只记 `diagnostic_only=1 publish=0`，不发布。

## Evidence
- `src/platform/vita/avc_probe_video.c`：一次 edit 5 hunks（enum/state、helper、ladder、present）；C/C++ clean。
- `src/platform/vita/avc_probe_main.c`：一次 edit 2 hunks，v6→v7 日志路径与启动 stamp；C/C++ clean。
- `tools/vita/build_avc_probe.py`：一次 edit 1 hunk，`PROBE_NAME` v7；linter 仅报既有 `sys.stderr/sys.argv` 误报，未改字节。

## Open questions
- `g_stop_all` 是 main 的 static（line 228），present 无 cancel 参数，阶梯内无法读取；阶梯限单次 present 内 4 场景，main 前后已检查。若需阶梯内停止，需父授权 main 只读导出或 present cancel 参数。V4 取 2MiB scanout 而非 4KiB verts 以防越界。未做第二次写；g_stop_all 跨 TU 为唯一需裁决项。
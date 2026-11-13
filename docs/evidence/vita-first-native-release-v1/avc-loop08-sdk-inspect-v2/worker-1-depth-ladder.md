## Result
三文件各一次 edit 已完成：video.c 新增真实 S8D24 tiled 深度块（失败仅 `depth_real=0`、owner retained、presenter 继续）、W1/W2/W3 三变体阶梯、`depth_mode` 采纳与复用、W3 跳过两次 `SetUniformDataF`、cache-contract 如实日志；main 仅 stamp+日志路径 v8；builder 仅 `PROBE_NAME` v8。未编译、未真机运行、未提交。

## Evidence
- `avc_probe_video.c`：edit 输出 “Successfully replaced 14 block(s)；✓ C/C++ clean · 813ms”。代码点：variant 1216-1225（W1 1218/W2 1220/W3 1222）；W2 skip 1236-1241；采纳写 `g_video.depth_mode` 1257；深度 alloc/map/init 871-910；BeginScene 深度选择 414-419、ALWAYS/DISABLED 深度状态 430-444；W3 uniform skip 477-483、517-523；cache 行 1199-1206；shutdown depth owner 日志 1418-1440。
- `avc_probe_main.c`：edit 输出 “replaced 2 block(s)；C/C++ clean · 725ms”；L91、L2100 均为 v8。
- `build_avc_probe.py`：edit 输出 “replaced 1 block(s)”；L57 为 v8。随后仅报 5 个 pre-existing `sys.stderr/sys.argv` 分析器错误（L182/357/361/371/386），未改字节（边界禁止为 style checker 修改，且每文件仅一次 edit）。
- 已读 `build/vita-avc-abi-probe-v8/source-before/manifest.json`，三文件 `matchesGitHeadV7=true`。停父条件触发一次（manifest 缺失 + 前提 A 不成立），父已裁决；无第二次写。

## Open questions
none
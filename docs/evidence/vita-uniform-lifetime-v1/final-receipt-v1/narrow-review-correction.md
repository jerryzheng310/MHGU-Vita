## Result
一次 edit 成功，4 hunk 全在 `gxm_scene.c`：(1) 211–216 行仅注释改写为“Draw using the reserved default uniform buffers (container14, not explicit slots0..13)”（原 211–215，无新 container 查询/分支）；(2) 删除原 266–268 行新 macro 注释+`GS_UNIFORM_LOCAL_REFUSAL 2`；(3) 2111、(4) 2128 行两个 NULL-buffer 分支改 `return GS_FRAME_LOCAL_REFUSAL;`，`gs_fail_setf`/noSDKerror 措辞与 loop、真实 SDK 非 0 返回均原样。改后 SHA `666b568f4c4c985064b4d611bb06b8a0ca2c20f82032a00e55c214144b1c7796`，209205 B / 4329 行（原 209389/4331）。h、aot SHA 与 manifest 一致未动；未跑编译/lint/测试/验证。

## Evidence
- 基线核对：`07d77b86…e907db  src/platform/vita/gxm_scene.c`，209389 B，mtime `2026-11-12 20:57:01.358` 与 manifest 完全一致。
- edit 后 `git`-free 对拍 `diff -u snapshot src` = 仅 4 处 hunk（@@208,11 +208,12 / @@263,9 +264,6 / @@2110 / @@2127），无附带改动。
- `grep -n GS_UNIFORM_LOCAL_REFUSAL` → 无匹配（rc=1）；`return GS_FRAME_LOCAL_REFUSAL;` 现于 2111、2128、3359 行。
- 断点结构：266 `#define GS_FRAME_LOCAL_REFUSAL 1` 紧接 267 `#define GS_DEPTH_W …`，无空行残留。
- `sha256sum src/platform/vita/gxm_scene.h src/platform/vita/aot_main.c` → `701d898…149f7a` / `3a59f4b…4a951d`，与 manifest 相同。

## Open questions
none（一处非阻塞观察已在 reviewFindings 报告、未改：264–266 行 v58 注释仍写“latch refusal”，而该码现在也用于 uniform reserve rc0+NULL 场景，注释覆盖面偏窄）。
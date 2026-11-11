## Result

链路（行号原文）
1) aot.log:82 `tex0 init linear rc=0x805b0009`；:83 `tex0 refused ... scene aborts`；:72 白块同码。0x805B0009=SCE_GXM_ERROR_UNSUPPORTED（gxm.h:28），GXM 拒 UBC3 线性纹理，与 romfs 无关。
2) aot_main.c:169-171 调 `res_screen_show("UBC3 SCENE",reason)`；log:84-87 同链路。
3) res_screen.c:134 收两行；:141-142 `(void)line1;(void)line2;/*wording baked*/`；:152-154 memcpy `res_msg_rgba`；:167 `image 512x128`。
4) res_screen_image.h:2 `Baked startup diagnostic: RESOURCE CHECK FAILED / ROMFS IS EMPTY`，:7-9 512x128；屏上即此旧图。
5) 真 romfs 检查仅 resource_check.c:101-129（seen==0→:128 `is empty: no game archive can be served`）；aot_main 未调 res_validate，log 无 romfs 行；aot_main.c:37-40 仅喂 aot.log，资产内嵌。active 无旧 assetroot 扫描。

清理（解耦 active，历史不删）
- res_screen.c:46 删 include；:137-138、:152-154、:167 删；res_screen_show 组数组转调 res_screen_show_lines()（:257，字模 res_screen_font.h:8-14）。res_screen.h:11-13 改“渲染实参”；:1-32 注明 baked 停用、留史。
- res_screen_image.h/bake/resource_check.c 不改不删；resource_check 保持 dormant，勿接回 aot_main（内嵌 pack 必误报）。
- platform/vita 仅 aot_main.c:170 调用。

唯一错误字段
gxm_scene.c 增 `static char s_fail_detail[96]`，gs_tex_init 失败（:1498-1502 只 return false）写 `tex0 UBC3 init rc=0x805B0009 UNSUPPORTED`，`gxm_scene_last_failure()` 暴露；日志与屏幕只吃它，删双参。限四文件则 aot_main 内 `char detail[96]` 写 status=1+see log（诚实无 rc）——需父定是否动 gxm_scene 两行。

## Evidence

- `grep -n 'tex0\|res-screen\|scene not shown' debug/aot.log` →
  `72: white tile 8x8 UBC1_ABGR init linear rc=0x805b0009`
  `82: tex0 init linear rc=0x805b0009 (linear-only; ... no swizzled fallback)`
  `83: tex0 refused and no white tile to substitute: scene aborts`
  `84: [aot-main] scene not shown: result=1`
  `87: [res-screen] message shown: 960x544 image 512x128 at (224,208)`
- `grep -n '805b0009' ` none in source; `/usr/local/vitasdk/arm-vita-eabi/include/psp2/gxm.h:28` → `SCE_GXM_ERROR_UNSUPPORTED = 0x805B0009`.
- `res_screen.c:134-167` read: `res_screen_show` discards both args at :141-142 and blits `res_msg_rgba`; `res_screen_image.h:2` caption and `:7-9` 512x128/pitch 2048; `resource_check.c:101-129` is the only `romfs`/`RES_EMPTY` code and no caller in platform/vita.
- Call-site grep in `src/platform/vita`: only `aot_main.c:170` uses `res_screen_show`; `memprobe/main.c:306` uses `res_screen_show_lines`; `aot_main.c` never includes `resource_check.h`.
- No files modified, no build/tests run (read-only task).

## Open questions

- Writer scope: may the follow-up GO touch `gxm_scene.c/.h` (one static buffer + one accessor) so the screen shows the real `0x805B0009`, or must the fix stay inside the four files and display only `status=1; see aot.log`?
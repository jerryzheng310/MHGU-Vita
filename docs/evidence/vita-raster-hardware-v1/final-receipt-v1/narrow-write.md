## Result
已按最新收窄完成 Scene59：3 个目标文件各恰好一次多 hunk edit，无失败、无第二 edit、无 partial。C 撤除 stencil/viewport/regionClip 与 colour SetClip/guard、恢复 opaque NULL blend、仅删初始化 blackout，teardown/双 buffer/retention/probe 及上轮 4-ring/Draw/ProgramCheck/USSE 日志均未动；aot_main 与 header 仅更新 v59 注释/启动措辞。未运行编译、lint、测试、网络或硬件验证。

## Evidence
- `src/platform/vita/gxm_scene.c`: top 133-160; decl 470; common-state 2819; reset 3286; init blackout 3362; opaque 3558; colour clip 3723. `grep` 无 `s_common_state_logged`、stencil/RegionClip/SetViewportEnable/ColorSurfaceSetClip、`SceGxmBlendInfo opaque`、init blackout 残留；teardown `SetFrameBuf(NULL)`/Wait 仍在 3103-3117。
- `src/platform/vita/aot_main.c`: 1, 184-190, 231-234；`src/platform/vita/gxm_scene.h`: 258-264。
- 静态 `diff -u` 对 `build/vita-scene/raster-hardware-v1/before-narrow-fix/` 仅显示上述目标 hunk；C 末尾 `SDK framebuffer submissions ... not visual acceptance` 未变。
- 新 SHA/bytes：C `dce597f7...41822` 185841B；h `5f3119c1...79686` 17542B；aot `0fd76535...46593` 10621B。

## Open questions
none
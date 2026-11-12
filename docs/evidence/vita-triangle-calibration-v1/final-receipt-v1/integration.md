## Result
已按“每文件恰一次 edit、多 hunk”完成集成，无第二 edit、无失败重试、无 partial 回滚；未跑 Git/编译/生成/lint/测试/网络。gxm_scene.c 一次 edit 共 15 个 hunk，gxm_scene.h 1 个（仅注释、无 ABI），aot_main.c 2 个。失败归属：若父 LSP/build 报错，属本集成 hunk，需父重新授权一次编辑；运行期 tri 初始化失败按设计仅 disable，不吞原绿控制。

## Evidence
- 预编辑 SHA 与 manifest 完全一致：gxm_scene.c 6706…、gxm_scene.h bf98…、aot_main.c 3821…。
- 现 SHA/bytes：gxm_scene.c `e7e6dfb136c2ebacee7942bfc60ad02ed72c5e74b0b5e320f791bef34ea28e4a` / 212487B；gxm_scene.h `0aad2160a1c7a0d79b8658f4ab21ab969c98a3af21afa4d37ee3d04476867712` / 19897B；aot_main.c `68a6527979b6adc2c5a1d34d11c6e9ebb8117d612cade9001ad5884627e0cceb` / 11462B。父新 header 未动：`eb0290d245ac01ec8fa9162b92b7c8142a66216f076578d73091499d7db45561`；CG/GXP 未触碰，docs 三文件 SHA 与 manifest 一致。
- gxm_scene.c hunks：v62 注释；include 新 header；TRI_VERT=512/TRI_INDEX=592 宏；s_tri_vp/fp/ready/overlay_ok；gs_overlay_init 用 gs_vertex_write 写 64px 左上三角（uv0、索引 0,1,2）；gs_overlay_layout 改 bool 并加入 tri 区间；新增 gs_tri_programs_init（真实 rc/regIndex/defaultUBraw 全记录，失败不换原 shader）与 gs_draw_tri_control（depth ALWAYS/no-write、唯一 gs_draw_submit、还原 s_vp/s_fp/LESS/front 写开）；gizmo 后 EndScene 前 +1 Draw；show resetNULL；teardown 先 Release 新 FP/VP，仅 rc0 才 NULL，失败保留 ptr 并保留 patcher+host/UBUF/VUSSE/FUSSE；bgFP 后调用 tri init。
- 布局按宏实算并打印：sky0..156 gizmo192..348 bg384..492 tri512..584/592..598 tile4096..4352 grad8192..10240 block12288，全部 disjoint；不满足时 tri 本地 disable（无 SDK rc、不用错误指针）。
- LSP：gxm_scene.c、gxm_scene.h 均返回 “C/C++ clean”；aot_main.c 仅首行/startup 文案改为 v62：green2D 右上、cyan3D 左上、无 texture/matrix/uniform、原 55 Draw+1=56 且注明仅新 control 非游戏验收。

## Open questions
none
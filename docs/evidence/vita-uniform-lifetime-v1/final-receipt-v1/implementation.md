## Result
Scene64 完成：13 个显式 `Set*DefaultUniformBuffer` 调用全部删除（C 内 grep=0），改由唯一 helper 对每个真实 Draw 做一次 V/F Reserve→SetUniformDataF；原始 55 Draw 数不变，tri 控制不调用 helper。

接缝：sky 1 对 identity/white；mesh 每 Draw 1 对 mvp/white；actor 每 batch 1 对 mvp/white；bones 在 LESS 前、ALWAYS 前各 1 对 mvp/bone_tint；gizmo bg Draw 前 1 对 identity/bg_tint，3 axes 循环内各自 1 对 gizmo/tint，无 bg 时 axes 仍各自 pair。bones 第二对插在 ALWAYS depth func 后、Draw 前；gizmo 顶部未消费 V 预留与 bg 后共享 V 重预留已删，bg helper 仅在 `s_fp_bg!=NULL` 分支，axes helper 无条件在循环内。所有矩阵/颜色/纹理/VP/FP/depth/viewport/排序值原样。

无新资源：diff 无 alloc/map/transfer/shader 创建；v62 两 marker 函数体 SHA 前后一致（tri `8f5f3cd3…`、calib `f7c69bfc…`）；`gs_draw_submit`/`gs_fail_setf`/`gs_scene_abort` 函数体 SHA 一致（`69facf84…`/`6c3f091d…`/`01993674…`）；UBUF 0x4000、GXP 头未动。aot startup 已加 v64 说明（per-Draw Reserve/write/Draw、no rebind/remap、shader assets unchanged、not root/fix）。

每 file 一次 edit：C 16 hunks → SHA `07d77b86…`，209389 B，mtime 20:57:01.358；H 1 hunk → `701d898d…`，20522 B；aot 3 hunks → `3a59f4b9…`，11840 B。编辑前 source 与 before-fix manifest 完全一致（`e7e6dfb1…`/`0aad2160…`/`68a65279…`）。未跑编译/lint/测试/Git/网络；仅 grep/diff/sha256sum/stat。
## Result
已按 v63 完成三文件修改（各恰一次 edit，多 hunk）：新增统一 uniform 绑定 helper，每 draw 读取参数真实 `containerIndex`；container 0 保持原 default-UB 三步，非 0 写入 UBUF 尾部自有槽并调用 `Set{Vertex,Fragment}UniformBuffer`；新增原 `s_vp` + `calibration_tri_fs_gxp` 的中心 (476,268) 64px 青色判别三角。未编译、未运行、未实机验证。

## Evidence
- helper：`gs_uniform_bind(vertex_stage, who, id, param, data, components, out_buffer)`，及 `gs_uniform_bind_mvp/tint` 包装；14 个调用点：mesh、actor batch、bones、sky、gizmo、gizmo bg、gizmo axes（mvp）；mesh、actor、bones、sky、gizmo bg、gizmo axis（tint）；tri mvp。原 Reserve/Set/SetDefault 序列已无残留调用（仅 helper 内）。
- UBUF：`GS_UBUF_PATCHER_BYTES=0x4000`；vert 槽 `[0x4000,0x4380)` 14×64，frag `[0x4380,0x4460)` 14×16；尾页 0x1000，`GS_UBUF_BYTES=0x5000`；`pp.bufferMemSize` 仍 0x4000。init 打印 `sceGxmShaderPatcherGetBufferMemAllocated()` 与 disjoint 判定；helper 每次复核 `used<=slot_off`。
- 控制：overlay 608..680 / 688..694；layout 链 598≤608、680≤688、694≤4096；FP 用同 `fs_id` 链到 `sceGxmVertexProgramGetProgram(s_vp)`；identity mvp 走同一 helper；失败只清 `s_tri_mvp_ready`，teardown 仅 rc0 清指针，否则 `retain_patcher`。
- 改后 SHA256：gxm_scene.c `5aeba8c9537e52bb6e4101bcbe50455c4eecd6e4f5c8cdade9ccc61034a41b0a`；gxm_scene.h `454f43a6d24bd3eaa73c68291a9ac70d3e8de217aa00e5b271cf2c34fd448850`；aot_main.c `05af3b7d65a9f1cc00830efb5e562d86e4a63b7eab1414ab4a366ec6f20c1380`。
- 验证事实：未编译/未 lint/未生成/未测试；仅只读 `diff`、`grep`、`sha256sum`；edit 工具对 gxm_scene.c/h 返回 “C/C++ clean”。

## Open questions
none
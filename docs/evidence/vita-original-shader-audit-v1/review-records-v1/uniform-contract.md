## Result
只证到一处 uniform 契约错误，且不在 v62：`containerIndex 14` 是 **default uniform buffer 的容器 ID**，显式 uniform buffer 只有 `0..13`；v63 把 14 当显式槽并本地拒绝是唯一可证错误（已撤回）。v62 的 `Reserve→SetUniformDataF→SetDefault` 交付 container14 数据，未发现可证违约；Reserve 后立刻 SetDefault 是"未知"而非"已证错"。因此没有契约依据的修复候选 → **unknown**，未改任何源码。

## Evidence

**1) default14 vs explicit 0..13（已证）**
- `/usr/local/vitasdk/arm-vita-eabi/include/psp2/gxm.h:1288` `#define SCE_GXM_MAX_UNIFORM_BUFFERS     14`；`:1630-1631` 显式绑定按 `unsigned int bufferIndex`；故显式槽只能 0..13。
- `/root/test/WineVita/toolchains/open-shacccg/src/backend/shader_profiles.cpp:597-601` `containers[]={{14,0,0,18},{19,0,18,2}}`；`:611` `{point_size...1,14,0,0,1,16}`；`:620` `default_uniform_buffer_count=18` → container14 的 `size_in_f32` 恰是全部 default-uniform 参数之和（matrix 16 + point_size 1，pad 18），19 是 literal 容器。同型证据 `:235` `{{14,0,0,16}}` + `:239` `{matrix,1,0,4,14,0,0,4,0}` + `:265` `default_uniform_buffer_count=16`；`:407/:416/:454`。`gxp_writer.hpp:65` 字段名即 `default_uniform_buffer_count`。
- 实机侧完全吻合：`.../capture-v62-v1/psv-aot.log:322` `defaultUniformBufferSize vprog=64 fprog=16`（=16/4 float，正是 container14 的 16/4）；v63 日志 `:327-328` `mvp: containerIndex=14 arraySize=4 ... resourceIndex=0`、`tint: ... arraySize=1`。
- `src/platform/vita/debug_ui_gxp.h:1-2` 明示 `ui_menu_v.cg / ui_menu_f.cg -> GXP by SceShaccCg 3.0`，即 14 是 Sony 编译器写出的，不是我方约定。
结论：14 = default 容器 ID（GXP 容器空间），不是 slot 下标；把 14 映射到显式槽（v63）可证错误。

**2) Reserve 后再 SetDefault：已证 / 未知**
已证：
- `biko3-vita/src/render/gxm.cpp:2358-2359` 原文 `"Reserve both default buffers for each draw; GXM consumes reservations when drawing."`；`:2360-2373` 每 draw 只做 Reserve→SetUniformDataF→texture/stream→Draw，**从不在 Reserve 后 SetDefault**。
- SetDefault 的另一用途证明其语义是"绑定任意 GPU 可见缓冲"：`:1341-1348` `allocBlock(... USER_RW_UNCACHE ...)` 得 `candidate->uniforms` → `slotUniforms`；`:2603-2610` `sceGxmSetVertexDefaultUniformBuffer(g_context, ... mesh.slotUniforms)`；`:1105-1117` 先 `sceGxmSetUniformDataF(mesh.uniformScratch.data(), ...)` 写 host scratch 再 `memcpy` 到 GPU 块 → SetUniformDataF 只按 parameter 布局做 CPU 写，GPU 读哪里由绑定指针决定。
- v62 实机：reserve 指针落在 context ring（f0 `vbuf=70200000 fbuf=70180000`，即 VERTEX 2MiB/FRAGMENT 512KiB ring base；f60 `70297df8`=+0x97df8），f0 CPU 回读即 identity/white（log `:323-327`），且 56/56 draw rc0（`:400`），无任何 bind/set 失败行。
未知（无源码/注释可判）：
- Reserve 返回的 ring 指针再交给 SetDefault 是冗余、等价，还是使 driver 以"已显式设置"跳过 reservation —— 公开头 `gxm.h:1591-1595` 无注释，无第二份可机验实现。
- GPU 是否读同一地址、reservation 的精确 consume 时点（"Draw 消费"仅来自参考注释）；每 draw in-flight 版本由 ring wrap 门控，未证。
- `SetUniformDataF(...,0,16,...)` 对 `arraySize=4` 参数的跨数组写：设备 rc0，但文档缺，仍属未证。

**3) 参考工作路径差异（不据此判错）**
参考每 draw 重设 VP（`:2356`），v62 整场不换 `s_vp`（`gxm_scene.c:3243`）；参考对 skinned 用持久块+SetDefault，v62 14 处调用点（`:2137-2162` mesh、`:2237-2265` actor、`:2345-2370` bones、`:2527-2552` sky、`:2659-2714` gizmo）全部 reserve；v62 每处额外 SetDefault。上传尺寸与参考一致（16/4），故差异本身不构成错误。

**4) 契约候选：unknown**
唯一近似候选是删掉 Reserve 后的 `Set*DefaultUniformBuffer`（使序列与参考同形，`gxm_scene.c:2537/2552` 等），依据只有"参考不这么做 + 一句注释"，不满足契约证据，按规则不提交、不改 55 draw 模板。

**顺带一条不属 uniform 的硬事实（影响归因）**：`gxm_scene.c:2954-2957` probe 取 9 个 8×8 窗，中心窗即源 (480,272)；log `:409-410` `576 px bg=0x1E1E1E1E:512 blackRGB:0 other:64 ... centre=1e1e1e1e`。sky 顶点是 clip-space w=1（`:1813-1822`）且 `CULL_NONE`（`:3245`），identity mvp 与矩阵内容无关，屏幕中心却仍是 clear 色、且 **blackRGB=0**（若光栅化但 tint/mvp 为 0 会写黑像素）。即：原 55 draw 在顶点覆盖阶段就无输出，uniform 未达与 VP 自身坏仍不可区分。

## Open questions
none
## Result

上游 Vita3K master reference（source.json：`raw.githubusercontent.com/Vita3K/Vita3K/master/vita3k/modules/SceGxm/SceGxm.cpp`，sha256 `cdf000c5…`）；非用户 emu 精确 revision 直证。

1) Reserve/Set 交接：`SceGxm.cpp:3682` `size=program->default_uniform_buffer_count*4`；3687-3689 size==0 时返回 null 并写 default 槽；3707-3709 立即把 ring 切片写进 `fragment_uniform_buffers[SCE_GXM_DEFAULT_UNIFORM_BUFFER_CONTAINER_INDEX]` 并置 `was_frag_default_uniform_reserved`；vertex 3727/3732-3734/3752-3754 同。`SetFragmentDefaultUniformBuffer` 3979、`SetVertexDefaultUniformBuffer` 4363 只覆盖同一槽，仅查 null（3975/4359），不拷贝、不校验是否来自 Reserve、不查 size。default 容器常量在本 CPP 只有符号、无定义（3689/3709/3754/3979/4363）→ 数值 **unknown**，不能由该文件确认 14 或 0。

2) Draw：`gxmSetUniformBuffers` 2326-2356 在 draw 时遍历 state 槽；2328 跳过空/0；2332 长度=`sizes.at(i)*4`；2340/2351 按 mapped region 截断；2355 `renderer::set_uniform_buffer(..., bytes_to_copy, buffers[i])`。uniform 是 draw 时把 guest CPU pointer+长度交给 host（Set 时无快照）；draw 后 2458-2467 推进 ring 才可复用。texture 是 Set 时值快照（4001 `state.textures[idx]=*texture`，4002 dirty），draw 时 2407/2411 `renderer::set_texture(..., textures[idx])`，只发 dirty（2398-2411）。CreateVP/FP 本身无 uniform 处理：4619/4701 只把 GXP+attributes 交给 `renderer::create`；draw 用的 `uniform_buffer_sizes` 来自 `renderer_data`（2384/2386），其生成在本 CPP 外。

3) 绕过/未建模：`SetUniformDataF` 仅查 category/non-null（4225-4226），4302-4304 按 `resource_index*4+offset` memcpy 到调用者指针，不校验 default 容器归属/Reserve 尺寸；SDK `SCE_GXM_ERROR_UNIFORM_BUFFER_NOT_RESERVED`（gxm.h:36）从不返回；`was_*_reserved` 只用于 draw 后 ring 记账（2458-2467），从不校验。`container_index` 仅由 getter 导出（3581-3584），Reserve/Set/draw 全不使用 → 模块级 container-blind。`SetFragmentTexture` 仅查 index<16（3997），不验格式/对齐。可证的是 emu 侧无 PDS/容器归属/尺寸校验；真实硬件 PDS/USSE 具体规则单凭此 CPP=**unknown**（不假设 shader 被源码重编）。

4) 项目源码候选：**无可证的 root 候选**。唯一项目侧缺口是 `gxm_scene.c:4105-4123` 按名字取 mvp/tint 后强制 16/4，却从不调用 `sceGxmProgramParameterGetContainerIndex`（SDK gxm.h:1785；项目仅 2585-2589 记录 resource index）；但实测 container14 与 default 绑定相容，不能据此 claimRoot。若必须落一个可检验点，就是该 container index 未记录，而非已证缺陷。

## Evidence

- Read-only commands: `grep -n`, `awk 'NR>=…'`, `sed -n` on `SceGxm.cpp` and `gxm_scene.c`; no writes, no build/test/git.
- `SceGxm.cpp`: 3682/3687-3689/3707-3709 (reserve frag), 3727/3732-3734/3752-3754 (reserve vert), 3979/3975 (set frag default), 4363/4359 (set vert default), 4001-4002/3997 (set frag texture), 4225-4226/4302-4304 (SetUniformDataF), 4619/4701 (Create FP/VP), 2326-2356/2407-2411/2458-2467 (draw path), 3581-3584 (container getter).
- `gxm_scene.c`: 2486 (gs_draw_sky), 2532/2547 (uniform uploads), 2537/2552 (default binds), 2596 (texture unit 0), 4105-4123 (parameter setup, no container query), 2564-2566 (default size logged).
- `psp2/gxm.h`: 1288 `SCE_GXM_MAX_UNIFORM_BUFFERS 14`; 36 `SCE_GXM_ERROR_UNIFORM_BUFFER_NOT_RESERVED`; 1785 `GetContainerIndex`; 1770 `GetDefaultUniformBufferSize`; 1591-1595/1893 prototypes.
- No files changed; no tests run.

## Open questions

none
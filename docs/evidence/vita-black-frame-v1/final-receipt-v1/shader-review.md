## Result
只读核对结论：v57 的 GXP 元数据、C 侧 attribute/stride、mvp/tint uniform 上传**实际匹配**，未发现能解释全黑的格式错误。`debug/aot.log` 的 `mvp=4` 只是矩阵每行分量数，实际上传 16 个 float；全黑不是 shader/vertex/uniform 格式本身造成的。

## Evidence
- GXP 元数据（`build/vita-gxp/debug-ui-v1/ui_menu_v.gxp`、`ui_menu_f.gxp`，只读 `gxp_info.py`）：
  `mvp cat=1 type=0 comp=4 container=14 array=4 resource=0`，vertex default uniform=16 floats；
  `in_pos cat=0 comp=4 semantic=0x0B(POSITION) resource=0`；
  `in_uv cat=0 comp=4 semantic=0x0E(TEXCOORD) resource=4`；
  `tint cat=1 comp=4 array=1 resource=0`，fragment default uniform=4；
  `tex cat=2 sampler resource=0`。
  `debug_ui_gxp.h` 的 308/320 字节与这两个 .gxp 逐字节相同。
- 代码：`gxm_scene.c:3069-3078` 写 `offset=0/F32x4/regIndex=in_pos`、`offset=16/F32x2/regIndex=in_uv`；`:3082` `streams[0].stride = 24u;`；`:3140-3151` 先读 `GetComponentCount`=4，随后 `s_mvp_comp = 16u; s_tint_comp = 4u;`；`:1942` `sceGxmSetUniformDataF(vbuf, s_mvp_param, 0u, s_mvp_comp, mvp);`，`:1957` tint 用 4。GXP 对 attribute 的 `comp=4` 是寄存器宽度（in_pos 也是 4），实际宽度由 .cg 的 `float2` 决定，attr `componentCount=2` 正确。
- 顶点数据：`gs_vertex_write` `gxm_scene.c:1661-1668` 写 `(x,y,z,1,u,v)`；packer `ubc_pack.py:244` `VERTEX_STRIDE_OUT = 24`、`:3103` `'<6f'`，与 offset 0/16、stride 24 一致。
- 矩阵/输出：`gs_mat_mul` `:583-596` 是 row-major `M*[x y z 1]`，`:835` `gs_mvp`；`ui_menu_v.cg:3` `uniform float4x4 mvp,`、`:7` `mul(mvp, in_pos)`；`ui_menu_f.cg:2-4` `sampler2D tex`/`float4 tint`/`out_color : COLOR`；`:3090` fragment program 用 `UCHAR4`，`:3225-3227` 颜色面 `A8B8G8R8`/`OUTPUT_REGISTER_SIZE_32BIT`。
- 旁证（pinned toolchain 的只读 oracle，非本项目 argv）：`ui_menu_f.gxp` 的 5 条指令与 `oracle_corpus_v2` 的 `texture_tint_f` SDK 3.0 profile 逐字相同（sampler query `0x0301`）；`ui_menu_v.gxp` 的矩阵指令与 `vp-uniform-mul.cg` profile 相同，只多一条 UV varying。
- 仓库内没有离线 shader 构建脚本/argv；`debug_ui_gxp.h:1-2` 只注明 "SceShaccCg 3.0 (offline open-shacccg oracle)"，`docs/vita-environment.md:48-49` 指向外部 pinned 工具链。嵌入字节与 .gxp 相同，本审计以该 .gxp 为准。

唯一在本审计范围内未证实的注册参数：opaque `s_fp` 用 `blendInfo=NULL`（`:3090-3091`），而菜单的 opaque program 用显式 `colorMask=SCE_GXM_COLOR_MASK_ALL, colorFunc/alphaFunc=SCE_GXM_BLEND_FUNC_NONE`（`gxm_menu.c:915-924`）。若实机把 NULL 的 colorMask 当 0，所有走 `s_fp` 的 mesh/sky/gizmo 轴都不写颜色（只剩 `s_fp_bg` 的黑色半透明 quad），与"全黑、API 全 0"一致。

**最小确认/修复**：只把 `s_fp` 的创建改成和菜单相同的显式 `SceGxmBlendInfo`（`colorMask=ALL`、func NONE），其余不动。若画面出现，根因是 NULL 注册参数；若仍黑，则 shader/vertex/uniform 格式可排除，转查 v57 的 CDRAM color block/RT/scanout（`gxm_scene.c:496-556, 2674-2698`）。不需要改 GXP、stream 或 uniform 布局。

## Open questions
none
## Result
只读审计结论：在被审的三个文件中，找不到任何能"禁用颜色面/关掉 store"的控制被打开（颜色面是 `sceGxmColorSurfaceInit` 正常初始化，非 `InitDisabled`；SDK 里颜色面根本没有 force-store 开关，force-store 只存在于深度模板面且停在默认 DISABLED）。唯一能"在所有 pass 之前杀死 fragment、包括 identity 天空、且 rc 全 0、CPU 清屏原封不动"的公共状态是**前/后 stencil 比较函数从未被写过，而 S8D24 深度模板面是启用的**；第二候选是**颜色面 clip 从未设置也从未读回**。三个候选中没有任何一个是"未写必然错"，均给出设备上的最小判定实验。

## Evidence

**已排除（有据）**
- 颜色面：`gxm_scene.c:3617-3621` A8B8G8R8 / LINEAR / SCALE_NONE / 32BIT，960×544，stride 960；读回 data/stride 与块一致（aot.log:281-284 `data=61100000 stride=960`）。全文件无 `sceGxmColorSurfaceInitDisabled`、无 `SetFormat/SetData/SetClip`。
- forceStore：`gxm_scene.c:3656` 只设了深度 `FORCE_LOAD_DISABLED`；`sceGxmDepthStencilSurfaceSetForceStoreMode` 全文件 0 次调用，gxm.h:982-985 其 DISABLED=0，与默认一致，且与颜色无关。
- viewport：`gxm_scene.c:2755` `(480,480,272,272,0.5,0.5)` 正好把 NDC 映到 960×544；gxm.h:967-968 `SCE_GXM_VIEWPORT_ENABLED=0`，未调 `SetViewportEnable` 不构成"关闭"证据。
- region clip / cull / indexSource：全文件无 `sceGxmSetRegionClip`（gxm.h:120 `REGION_CLIP_NONE=0`）；`2748` `CULL_NONE`（gxm.h:164 =0）；`3457` `INDEX_SOURCE_INDEX_16BIT` 与 `2414/2018` 的 `SCE_GXM_INDEX_FORMAT_U16` 一致。
- 几何本身无懈可击：`gs_vertex_write`（1702-1709）写满 x,y,z,**w=1**,u,v（24B=attr0 F32×4@0 + attr1 F32×2@16，3443-3455）；天空是 `1727-1736` 的 ±1 全屏 quad + 6 索引，MVP=identity，深度 ALWAYS、不写深度、不剔除。这个三角形在 960×544 上不可能不产生 fragment——所以故障必在 fragment 之后的公共门闩，而非几何/MVP/相机。

**候选 1（最强）stencil 从未编程，S8D24 却是启用状态**
- `gxm_scene.c:3644-3646` `S8D24 + TILED + stride=960 samples + depthData + NULL stencil`；全文件 grep `Stencil` 只有 441/3644/3651/3656——**没有一次 `sceGxmSetFront/BackStencilFunc` 或 `SetStencilRef`**。
- gxm.h:140-147：该比较字段的**全零编码就是 `STENCIL_FUNC_NEVER`**，ALWAYS=0x0E000000。它位于颜色写之前，一旦为 NEVER 则所有 pass、所有 draw 全部丢弃，rc 仍全 0，颜色面只剩 CPU 清屏——与 576/576=0x1E1E1E1E 完全吻合。
- 旁证：唯一确认能出像素的 2D 路径把深度模板面整个关掉（`gxm_menu.c:1119 sceGxmDepthStencilSurfaceInitDisabled(&s_depth)`），所以本工程从未真正验证过 stencil 路径。
- 判定（两行，改动前先 A/B）：BeginScene 后加 front+back `ALWAYS, KEEP/KEEP/KEEP, 0xFF, 0xFF`；或把 `s_depth` 换成 `InitDisabled` 再看 probe。

**候选 2 颜色面 clip 未设置/未读回**
- gxm.h:1730-1731 `sceGxmColorSurfaceGetClip/SetClip`；`gxm_scene.c` 两者 0 次调用、日志也未打印。若 Init 后 clip 四元组为 0，则没有任何 tile 落在 clip 内 → 全屏不 store → 只剩 CPU 清屏，且 transfer 读到 0x1e。
- 判定：在 3629 后加 `sceGxmColorSurfaceGetClip()` 打印（纯读，零风险）。注意：我无法证明其默认值是 0，这只是唯一未被观测的颜色侧 store 控制。

**候选 3 "GPU 完全没写"与"draw 从未发出"在当前日志下不可区分**
- `2646-2648` 的 `sky=%u draw=%u` 第二项是 **back buffer 索引（draw_idx）**，不是 draw 计数；全文件没有任何 `sceGxmDraw` 计数器或每次 draw 的 rc 记录。`gs_draw_sky`/`gs_draw_actor_pass`/`gs_draw_bones` 是否走到 `2413/2130/2234` 都无证据（只有 mesh 打印过 `mesh%u tex=`）。
- 判定：在三个 `gs_draw_*` 的 `sceGxmDraw` 前各加一个 `s_draw_calls++` 并在 probe 行打印。

**明确未知**：本 SDK 头文件不含任何状态寄存器的复位默认值文档；我读到的是**编码值**（0≡NEVER/0≡ENABLED/0≡NONE），不能据此断言"未显式写 ⇒ 默认错"。候选 1、2 都是"未被观测的公共门闩"，不是已证实的缺陷。

## Open questions
none（候选 1 的判定实验属产品/设备验证决定，我未做任何写/编译/测试）
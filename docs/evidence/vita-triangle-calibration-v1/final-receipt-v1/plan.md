## Result
只读完成，未修改，也未编译：给出了一个零新分配、不动原 shader、资产、相机和55次调用、失败也不影响绿标定的最小接缝方案。

**1 可用 overlay 范围**
现有：sky[0,156)、gizmo[192,348)、bg[384,492)、tile[4096,4352)、grad[8192,10240)，块 12288。新增 TRI_VERT=512（3×24=72，对应区间 [512,584)）、TRI_INDEX=592（3×2，对应区间 [592,598)），584..592 是用于对齐的填充。证明：492≤512、598≤4096，与上述五段均不重叠，512/592 均 16B 对齐；gs_overlay_layout() 增加 tri 段与条件 `bg_hi<=tri_lo && tri_hi<=tile_lo`，判定仍由宏计算。

**2 patcher 入口与恢复点**
在 3827（s_fp_bg 之后）依次执行：ProgramCheck → RegisterProgram×2 → FindParameterByName("in_pos") → attrs={stream0,off0,F32,4,reg} → CreateVertexProgram(1 attr, streams={{24,U16}}) → CreateFragmentProgram(UCHAR4,MSAA,NULL,tri_vp)。新增 s_tri_vp/s_tri_fp（3494 置 NULL）；任一步失败只释放/NULL/记日志，不拒绝场景；3347 处 release。绘制：gs_render_frame 在 3120 的 gizmo 之后、3124 的 EndScene 之前调 gs_draw_tri_control()：深度 ALWAYS 并关闭深度写入 → 绑定 tri VP/FP → SetVertexStream(0,ovl+512) → gs_draw_submit(TRIANGLES,U16,ovl+592,3) → 记录 rc 但不 abort → 重新绑定 s_vp/s_fp，恢复 LESS/front 写开/back 写关。tri 无 uniform，不 reserve，也不改 VUB、FUB、相机、视图。

**3 自有 CG 与 argv（不执行）**
tri_v.cg：`void main(float4 in_pos:POSITION,out float4 out_pos:POSITION){out_pos=in_pos;}`
tri_f.cg：`void main(out float4 out_color:COLOR){out_color=float4(0.0f,1.0f,1.0f,1.0f);}`
`python3 /root/test/WineVita/toolchains/shacc_host.py /root/MHGU-Vita/build/vita-gxp/tri-v1/tri_v.cg --stage vertex --out /root/MHGU-Vita/build/vita-gxp/tri-v1/tri_v.gxp`
fragment 用同一 argv，把 `tri_v.cg --stage vertex tri_v.gxp` 换为 `tri_f.cg --stage fragment tri_f.gxp`。该 CLI 只产 GXP；GXP 到 gs_tri_gxp.h 数组是唯一新文件、另一步，需批准；不复制 biko。

**4 stream24/Draw/所有权**
顶点沿用 24B 共形（gs_vertex_write，uv 不取），写入已分配 GS_IDX_OVERLAY（3656 alloc、3660 init，CPU 一次写、GPU READ，原 teardown 释放），零新 alloc、map、纹理。draw 走唯一 gs_draw_submit：f0/f60 的 totalCalls 55→56、rc==0 时 successCalls+1、indexCount+3、sky 计数不变、lastRc 变为 tri rc。不改 s_vp/s_fp/s_fp_bg、aot_main.c、gxm_scene.h。

**5 能/不能证明与批准**
三角 (0,0)(64,0)(0,64)px = clip (-1,-1)(-0.8667,-1)(-1,-0.7647)，w=1、z=0；完整覆盖 probe 窗口 0（0..8），不碰绿块和 gizmo。成功时：左上青三角、probe other 0→约64、绿仍 1024green1024/sentinel0、多出 tri 各步 rc 行。证明第二套自有程序可建、无 uniform 或纹理的 clip 三角能在完整场景 PB 内以第 56 次 draw 存入后缓冲；不能证明原 55 draw 的数据、矩阵、纹理、深度正确，也不能在 tri 缺失时区分“整 pass 不 store”与“tri 路径失败”。
批准：①离线编译、构建、上机；②新文件 gs_tri_gxp.h；③仅按需讨论 Option B（单独 phase 只画 clear+tri、跳过 55 draw 以排除 PB 负载），本次不实施、不扩矩阵。
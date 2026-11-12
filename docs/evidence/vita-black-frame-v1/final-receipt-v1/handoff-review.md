## Review

**Correct**
- 诊断成立：单块 `s_blks[GS_IDX_COLOR]` 每帧 `memset(...,0x1E,GS_FB_BYTES)`（gxm_scene.c:2577）→ 同 base `SetFrameBuf(NEXTFRAME)`（2679/2684），LCD 正在扫描的 varange 被 CPU 反复改写，是确定的所有权冲突。`0x1E`≈12% 灰、视觉近黑，与“用户黑”相容，但仍不是唯一根因证明。
- 口径正确：SDK struct 定宽无 enum、不能据 metadata 断言 GPU shader 执行、不改相机/UV/纹理/flags，均与证据一致。

**Finding P1（闭合不成立的三处措辞/序列）**
1. 早锁存：`NEXTFRAME` 仅写“effective next frame”（psp2common/display.h:38-41），`sceDisplayWaitVblankStart` 仅写“Wait for vertical blank start”（display.h:79-81），header 无一句说 SetFrameBuf 已提交。故“一次 wait 后旧 front 当 back”不闭合。最小修：SetFrameBuf 后改用 `sceDisplayWaitSetFrameBuf`（display.h:103-105，“since last update of framebuffer”）作等待；仅当 frame0/1 `GetFrameBuf` 看到的 base≠刚请求的 back 时补一次 `sceDisplayWaitVblankStartMulti(1)` 并记录——不要常规双 wait（降到 30fps）。
2. `GetFrameBuf` 命名/证据力：枚举只有 `SCE_DISPLAY_SETBUF_IMMEDIATE/NEXTFRAME`（psp2common/display.h:36-41），**无 CURRENT**；GetFrameBuf 文档只有“Get current framebuffer parameters”+“One of SceDisplaySetBufSync”（display.h:29-39），对 get 无语义说明。它能记录“实际 latched base”，但不能当已提交的证明，也不能作 free 依据。
3. `sceGxmTransferCopy` 18 参原型在 gxm.h:1895、`sceGxmTransferFinish` 在 gxm.h:1898，两者**无 doc 注释**；gxm.h:1295-1298 只有 COLOR_SURFACE_ALIGNMENT=4/TEXTURE=16/DEPTHSTENCIL=16/PALETTE=64，**无任何 transfer 对齐量、无 stride 单位说明**。故只能声明“RAW32+LINEAR+自定 stride 的原型存在”；srcStride=3840、destStride=128 与 960x544 A8B8G8R8 线性面（gxm_scene.c:3225）及 32x32=4096B 自洽（3×8=24≤32，偏移 0/8/16 自洽）。Finish 返回 int，须收 rc 并 log（与 void 的 sceGxmFinish 不同）。
4. “从 colourSurface 拷”不可实现：`SceGxmColorSurface` 是 0x30 字节不透明 pbe 结构（gxm.h:1191-1196），无可查数据地址；源必须是该 buffer 的 `GsBlk.base+srcX/srcY`，故 base 与 surface 需成对保存。

**Finding P2**
- 判据必须 4 字节全等：`GS_SKY_TOP_R`=30=0x1E（gxm_scene.c:220），只看 R 会把正常天空顶行误判为 clear；并须 log `s_sky_tex_ready`（false 时面板本来就保留 clear 色，2305-2311），否则 0x1E 不可解释。
- 入口 front 未知：首次 memset 前应以 GetFrameBuf 结果或先 detach 决定 front（aot_main.c:219 目前每进程只进一次，风险低但不该假设）。
- 两块 CDRAM 各 0x200000（GS_COLOR_ALLOC_BYTES）共 4MiB：第二块失败必须记真实 rc、按现策略拒绝，**不得静默回退单 buffer**（会重建本次要修的 bug）；新块进 `GS_IDX_*` 枚举、各自 map（gs_blk_map_color）、gs_teardown 循环已通用。
- B 有据：gxm.h:1800 对 `blendInfo=NULL` 无语义说明，显式 `colorMask ALL`+`SCE_GXM_BLEND_FUNC_NONE`（gxm.h:1026）可写，与 s_fp_bg 现有写法（gxm_scene.c:3105）一致；不动 shader 字节。

**D 出处** `display.h:24-25`：“If NULL is provided as pParam pointer, output is blacked out.” —— 支持 detach NULL，但**只文档化黑屏，未写停止扫描或释放 varange**。故不得写“确认不再 scan”，只能写“rc==0 且文档化黑屏 ⇒ 推断不再读；rc≠0 不 free、诚实记录由进程退出接管”；并注意 detach 会让后续画面一直黑到下一个 presenter 自设 fb。

**不确定性（真实未知，勿写成事实）** transfer stride 单位（字节/像素）、`syncObject=NULL` 是否允许、GPU 写后 CPU 能否直接读 uncached dest、GetFrameBuf 的 sync 语义、“黑屏”是否等于 varange 释放、第二块 CDRAM 能否分配、NEXTFRAME 的 latch 延迟是否有界（≤1 帧未文档化）、CDRAM_RW 的 CPU 缓存属性对 memset→GPU 可见性的影响。

**Merge verdict: OK with notes** —— 方向正确、范围恰当；按 P1-1/P1-3/P1-4 改序列与措辞后再实施，无需大框架或新同步对象。
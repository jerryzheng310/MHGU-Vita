## Result
结论：日志只能证明“所有调用返回 0”，不能证明像素到达 LCD；v57 唯一未验证的链路是 GPU 后缓冲内容与 LCD 实际扫描的 CDRAM 地址。下一步最小证据是 **GPU 侧回读**：在 `sceGxmFinish`（gxm_scene.c:2674）后用 `sceGxmTransferCopy`（勿用 CPU 直读 0x61100000，CDRAM 可能是缓存别名）把 8×8 稀疏网格 + 5 个定点拷到 UNCACHE 块，打印 u32 及 `==0x1E1E1E1E / ==0 / 其他` 计数；同时打印 `sceGxmColorSurfaceGetData/GetStrideInPixels(&s_color)` 与 `sceDisplayGetFrameBuf` 的 base。三个候选按此一次分流：

1. **呈现链路（CDRAM 未被 LCD 扫描）— 最高置信**。依据：v57 只改颜色块为 CDRAM/2MB（gxm_scene.c:146-152、502-541，日志 `type=0x09408060 base=61100000`）；每帧先 CPU memset 0x1E1E1E1E（2577），再 BeginScene（2578），Finish 后 `SetFrameBuf` 同一 base（2679-2684）。memset 保证缓冲至少是 0x1E1E1E1E，若 LCD 真在扫描它，就不可能是全黑；`set frame buffer rc` 只在失败时记录，日志无此行只说明调用被接受，不证明锁存。display queue 回调是空函数（448-450），与菜单设计“回调里 SetFrameBuf”（debug_ui.c:9）不同。确认：回读有天空/几何颜色而屏幕全黑，且 `GetFrameBuf` 的 base 不为 0x61100000 → 呈现。

2. **光栅化完全没写入（只剩 0x1E memset）**。依据：天空是唯一与相机/矩阵/深度无关的全屏 pass：clip-space 四角 ±1（1686-1695）、identity mvp（2332）、深度 ALWAYS 且不写（2373-2378）、draw（2372）；只要光栅路径正常，缓冲就必然被改写。顶点输入全是假设：`in_pos` F32×4@0、`in_uv` F32×2@16、stride 24（3070-3082），日志仅证明 patcher 接受（`in_uv` 资源号=4，aot.log:77），vert 程序参数/寄存器布局从未回读。确认：稀疏网格全部 ==0x1E1E1E1E（含天空区）→ 顶点/属性/视口状态，而非场景内容。

3. **片元输出全黑（天空把整屏刷黑）**。依据：天空全屏覆盖 + `tint=gs_white`（2347/2362）+ 唯一纹理 `tex` 假定 unit 0（2362）；若采样或 tint 实际为 0，整屏会被写成 0x00000000，而不是 memset 的 0x1E1E1E1E，这正好解释“背景/gizmo 也不可见”。确认：天空区回读为 0x00000000/纯黑且无 0x1E → 片元；若回读出现 (30,50,90)~(150,190,230) 渐变 → 排除片元，转候选 1。

不建议动相机/UV/权重/已初始化纹理，也不生成探针 VPK；上述只需回读 + 两行状态日志。

## Evidence
- 只读 grep/sed 上述文件；HEAD=f9fade3；aot.log 1300 行中无任何 `rc=0x...`、begin/end scene、SetFrameBuf、vblank 错误行；最后一个日志块是 frame 19260 + CROSS 冻结，仅证明循环继续。
- 关键行：gxm_scene.c:144-152、448-450、1686-1695、2332/2347/2362/2372-2380、2577-2592、2674-2684、2886-2887、3070-3082、3225-3245；aot.log:13（颜色块）、:77（vertex regs）、:332（gizmo 3 lines，即首帧走到 gizmo）、:333 起 frame 计数。
- 未改文件、未编译、未运行测试。

## Open questions
- GXP 的 mat4 行/列约定无法从 blob 看出；菜单设计自述要首帧探针自测（debug_ui.c:13-20），scene 直接假设 `clip=mvp*pos`（835-838）且不自测。但 identity pass（天空/backdrop）不受影响，故此项单独不能解释全黑，只能解释“有天空、无 mesh/gizmo 轴”。
- 片元 sampler 的 unit 号、LCD 是否能扫描 0x61100000、GPU 是否写过该地址：均无日志，需上条回读才能定。
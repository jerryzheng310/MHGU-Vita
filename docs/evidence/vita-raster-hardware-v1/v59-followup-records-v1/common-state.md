## Result
公共光栅状态已初始化；v59 无颜色写入的缺口不在 stencil/viewport/region/colour-clip setter。参考 biko3 真机确认的 3D 路径使用同一 S8D24 + `stencilData=NULL`、不设 stencil/ViewportEnable/RegionClip、NULL blend 且可见，所以“未设 stencil→NEVER”仍是无证据的默认 0 猜测；SDK 头没有默认值契约，stencil 默认应如实记为 unknown，不应再加 ALWAYS。真正的缺口是 patched program/uniform 交付从未闭合：v59 只记录 `Get*UsseMemAllocated` 而不拒绝 0，也从不调用 `sceGxmProgramGetDefaultUniformBufferSize` 或回读 reserved UB；模拟器正是 0/0 B 的 no-color 状态，PSV 224/384 B 只证明 patcher 分配了 USSE 字节，不证明顶点着色器收到 identity/matrix。

## Evidence
- PSV v59 `docs/evidence/vita-raster-hardware-v1/v59-pair-capture-v1/psv-aot.log:95-96,290,354-360`：USSE allocated 224/384 B；colour clip `(0,0)-(959,543)` enabled=1；55/55 draws rc0，318673 indices，sky 6 idx；576 px 全 `0x1E1E1E1E`。模拟器 `emulator-aot1.log:95-96,290`：USSE 0/0 B、clip `(0,0)-(0,0)`——仅模拟器，不能当硬件默认。
- `gxm_scene.c:2813-2839`：back-buffer memset 在 BeginScene 前；BeginScene 传 `&s_color[s_back_idx]`/`&s_depth`；随后 VS/FS、cull NONE、front LESS/write EN、back LESS/write DIS、viewport 480/480/272/272；sky 是 Draw 0。
- `gxm_scene.c:2388-2487`：sky reserve V/F default UB，上传 16-float identity + 4-float tint，stream 0=`overlay+0`，texture 0，depth ALWAYS/no-write，draw 6 个 U16 索引，再恢复 depth 状态。
- `gxm_scene.c:3759-3774`：`sceGxmDepthStencilSurfaceInit(S8D24, TILED, 960, depth_base, NULL)`、background depth 1.0、force-load DISABLED。`gxm.h:98` 明写 S8D24 是 packed 8-bit stencil + 24-bit depth；`gxm.h:1199-1205` 虽有两个指针，但 packed S8D24 的 NULL 是参考的实机用法，不是独立 stencil plane，也不禁用 surface。
- `gxm_scene.c:3556-3567`：opaque FP 用 NULL blend。`gxm_scene.c:3605-3617`：只打印 USSE allocated，不校验 0；全文件无 `sceGxmProgramGetDefaultUniformBufferSize`。参考 `biko3 gxm.cpp:1032,2049,2119` 会查该 getter，`2364` 的 2D wvp 上传 16 floats。
- `gxm.h` 零值契约：region clip NONE=0 (`119-124`)、depth NEVER=0 (`127-136`)、stencil NEVER=0 (`140-147`)、polygon FILL=0 (`177-185`)、two-sided DISABLED=0 (`955-958`)、WCLAMP DISABLED=0 (`960-963`)、viewport ENABLED=0 (`966-969`)、color mask NONE=0 (`1049-1056`)。因此“未设=0”只有 stencil 会阻断（depth func 已显式设），但 gxm.h 没有运行期默认值。
- 参考 `biko3 gxm.cpp:1863-1866` S8D24 TILED + `nullptr` stencil；`2339-2352` BeginScene + viewport/cull/depth，无 stencil/ViewportEnable/RegionClip；`1977-1991` plain FP 用 NULL blend、blended FP 用 mask ALL；V38 已由用户真机确认（README）。这直接反证 stencil-NEVER 与 NULL-blend-mask 两个猜测。
- 后续 pass 不覆盖 sky/viewport/surface：`grep -n sceGxmSetViewport gxm_scene.c` 只有 `2834` 一处；`2816` 后不再重 init colour/depth surface；sky draw 早于所有 mesh/bone/gizmo draw，后面的 program/depth/stream 切换不能改写已提交的 Draw 0。`draw f0` 的 `skyVert=70126000 skyIndex=70126090` 指向已映射 overlay 块，不是 `.rodata`。
- 576 样本是 `gs_probe_pixels` 的 9 个 8×8 窗口（`gxm_scene.c:2684-2733`），仅占 960×544=522240 的 0.11%；结论只覆盖这些窗口，不能写成“0 fragment anywhere”，但窗口含四角与中心、sky 又全覆盖，故失败在 Draw 0 或其之前。

**未排除的源差异（非光栅 setter）**：`gxm_scene.c:3301` parameter buffer 1 MiB，参考 `gxm.cpp:2249` 用 SDK 默认 16 MiB；patcher buffer `0x4000`（`gxm_scene.c:3455-3463`）对参考 1 MiB（`gxm.cpp:1873`）；MHGU GXP 头 version `0105` 对参考实机确认的 `0104`。这些是真实差异但均未被证明为根因。

## Open questions
两项最小只读观测，供父正式执行：
1. frame 0 在 sky 的 `sceGxmSetUniformDataF` 之后、`sceGxmDraw` 之前，打印 `sceGxmProgramGetDefaultUniformBufferSize()`（VS/FS）以及 sky 的 `vbuf` 前 16 个 float、`fbuf` 前 4 个 float 的原始位模式。只读 getter/内存，不改任何 GXM 状态。
2. frame 0 `sceGxmFinish` 后，用现有 4 KB probe 块做一次 `sceGxmTransferCopy`：源 `s_depth.depthData`（S8D24 TILED，RAW32，8×8），统计不等于 1.0 background 的 packed word。若 opaque pass 已写 depth，说明 GPU 确实光栅化、问题在颜色输出；若全是 background，说明没有 fragment。只读 GPU 侧判别，不新增 setter。
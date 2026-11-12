## Result
天空 pass 的 6 类 GPU 输入全部位于已 `sceGxmMapMemory` 的 `USER_RW_UNCACHE` 块内，地址、对齐、覆盖范围与生命周期均正确；没有 `.rodata`/stack 指针进入 GPU（`gs_identity`/`gs_white`/GXP 仅作为 SDK 复制源）。因此 576 样本恒为 `0x1E1E1E1E`（正是 CPU `memset` 字）不可能由任何输入地址/长度/覆盖错误解释：GPU 对颜色面 `0x61100000` 的 9 个窗口写入 0 个 fragment，连黑色像素都没有，所以不能判定 GPU 执行成功。probe 读的正是 f0/f60 实际绘制并发布的 `draw=0` 面（src=0x61100000），`f0 draw=0 back=1`、`f1 draw=1 back=0` 证明双 FB 交替正常、显示交接通，缺的是 3D 光栅输出。只读到此为止：剩余环节在 patched GXP 的硬件执行/渲染输出，无法再证。

| 段 | 指针/范围 | 映射/写者 | 结论 |
|---|---|---|---|
| sky VS | `ovl+0..95`，4×24B（pos f32×4@0，uv f32×2@16） | UNCACHE，READ `gxm_scene.c:3349-3350`；CPU 写 `1727-1730` | 静态、draw 前有效 ✓ |
| sky IDX | `ovl+144..155`（0,1,2,0,2,3） | 同块 | ✓ |
| sky draw | `Draw(TRIANGLES,U16,idx=+144,n=6)` `2413` | attrs `3443-3452` stride24 `3456` | ✓ |
| mesh VS/IDX | `pack+vertex_offset/index_offset`（64B 对齐）；actor=`skin_base` | pack READ `3290-3292`；skin READ `3319-3322` | skin 每帧 BeginScene 前重写 ✓ |
| UBO | `ReserveV/F→SetUniformDataF(16/4)→Set*Default` `2368-2393` | UBUF(patcher bufferMem) READ `3371-3372` | reserve→bind→draw 同 scene ✓ |
| tex | `s_sky_tex` 静态；data `ovl+8192..10239` | InitLinear rc=0，READ | ✓ |

两个证据候选：
1. GXP/patched program 从未做硬件校验：不调用 `sceGxmProgramCheck`，GXP 由 open-shacccg 生成；同对 GXP 在 `gxm_menu` 的“实机验证”只用 `GetComponentCount()`（=4）个 float 上传同一个 float4x4（`gxm_menu.c:1079-1081,474`），不构成可见输出证明。模拟器正常只证语义/元数据，不证 USSE 微码——这是“全 rc=0、0 fragment、模拟器 OK”唯一剩余方向。
2. UBUF 以 READ-only 映射（`3371-3372`），是唯一 GPU 读取却无 WRITE 的块；biko3 的 patcher buffer 映射 RW。uniform 是 CPU 写/GPU 读，未构成诊断，仅残余风险。

## Evidence
- `debug/aot.log:343-349,354-360`：`fb f0 draw=0 back=1 ... base=61100000`、`probe f0: src colour data=61100000 stride=960`、`576 px bg=0x1E1E1E1E:576 blackRGB:0 other:0`，f60 完全相同。
- `gxm_scene.c:1727-1736`（顶点/索引字节）、`2398-2414`（stream/texture/draw）、`3443-3457`（attr/stride/indexSource）、`3290-3292/3319-3322/3371-3372`（映射）。
- `debug_ui_gxp.h` 顶点着色器：`out_pos = mul(mvp, in_pos)`；`build/vita-gxp/debug-ui-v1/ui_menu_v.cg`。

## Open questions
none
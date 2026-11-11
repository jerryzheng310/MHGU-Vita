## Result
1. 直接根因是 PSV 实机 `sceGxmTextureInitLinear` 拒绝 UBC1/UBC3，返回 `0x805b0009` = `SCE_GXM_ERROR_UNSUPPORTED`（gxm.h:28）；白块 8x8 BC1 用已 `sceGxmMapMemory` 的 overlay 指针（gxm_scene.c:1686-1692）仍失败（aot.log:72），同块 8x64 `U8U8U8U8` linear 返回 `0x0`（aot.log:74），故不是指针、ABGR/1BGR 或调用时机；模拟器 aot1.log:72/81 的 rc0 不作实机能力证据。
2. 46 张 scene sheet 的 data 指针未 rebase 到 staged pack：`gs_tex_init(..., pack->blob, ...)`（gxm_scene.c:3019）→ `data=blob+offset`（1476）→ `InitLinear`（1490）；`pack->blob` 即 `scene_pack_blob`（aot_main.c:129-130；scene_pack_data.h:7），故 tex0 `data=8130abc0`，而 `staged base 70500000 + offset 2BE000` 应为 `707BE000`（aot.log:12/81）。几何已用 `s_blks[GS_IDX_PACK].base`（1771/1868），纹理漏了；这是潜在的 GPU 读未映射 .rodata 缺陷，当前被 init 失败遮住。
3. 当前输入是 tight row-major BC（Tegra block-linear 去除后，gxm_scene.h:77-79），不是 Vita GXM 的 swizzled/tiled；白块 fallback 也是 UBC1+linear，故首张 sheet 拒绝即整场 abort（3023-3024；aot.log:83），ABGR/1BGR 不是原因（1BGR 只强制 alpha=1，且会破坏 BC1 cutout/BC3 alpha mask）；具体 Vita UBC 块排列待第二任务 source 证据，不猜。

## Minimal fix contract
1. 纹理 data 必须用 `s_blks[GS_IDX_PACK].base + data_offset`，init 前校验 `data_offset+byte_count <= blob_bytes`；tex0 应打印 `707BE000`。
2. 白块 32 B 是 layout-agnostic 的（gxm_scene.c:1577-1579：“a swizzled fallback reads the same values”），可把同一块按 swizzled padding 全填白，用 `sceGxmTextureInitSwizzled` 做 8x8/64x64 的 PSV 探针；若 rc0，则确认 linear 是被拒部分，并排除 8x8 尺寸因素。真实 46 张不能照搬同一批 row-major 字节。
3. 真实 sheet 必须换成 GXM 支持的压缩 layout，并把 level0 从 row-major BC 转成该 layout 的精确字节排列；先过白块探针，再跑 46 张，最后用画面校验排列。
4. 若要保留“拒绝即白块替代”，白块改成实机已证 rc0 的非压缩 RGBA8（同 overlay block）；否则首张失败仍整场 abort。保留 `UBC1_ABGR/UBC3_ABGR`，不要用 1BGR 当修复。

## Evidence
- `aot.log:12` “pack staged base=70500000”；`:81` “tex0 data=8130abc0 offset=2875392”；`:82` “init linear rc=0x805b0009”；`:83` abort；`:72` 白块同 rc；`:74` gradient rc=0x0。
- `gxm_scene.c:1476/1490/3019` 指针链；`:2786-2792` staged copy；`:1771/1868` 几何 base；`:1686-1692` 白块 mapped 指针；`:2116-2123` RGBA gradient。
- `gxm.h:28` UNSUPPORTED；`:746/752` UBC1/UBC3 ABGR 与 1BGR；`:879-883` Swizzled/Tiled/Linear 枚举；`gxm_scene.h:77-79` 自述 tight row-major + linear-only。
- pack 已 staged 18993152 B，scene 用内嵌 `scene_pack_blob`，不走 romfs；`res_screen` 的 512x128 UI 帧是 abort 后显示（aot.log:86-87），不是本 rc 的原因，其源码不在允许读取范围。

## Open questions
- 需要第二任务给出 Vita GXM UBC 精确块排列及应使用 init（Swizzled/Tiled）的 source 证据；此前 layout 未定，不能验收“画面正确”。
- 8x8 白块尺寸因素尚未单独排除；若 swizzled 8x8 探针仍失败，应先换 64x64 mapped UBC 白块复测。
## Result
已完成 Scene56 源码准备：新增 `tools/mhxx/tex_gxm.py`，`ubc_pack.py` 在写 blob 前把选中的 46 张 BC1/BC3 全部按块 native 化为 GXM swizzle（严格 inverse/roundtrip、bit3、gxm hash/profile）；`gxm_scene.c/.h` 改为从已 map 的 staged pack base+offset 取纹理、只调 `InitSwizzled`、删除 white 资产替换并新增 `gxm_scene_last_failure()`；`aot_main.c` 把真实 rc/tex/阶段送到屏，`res_screen.c/.h` 改走 `show_lines`，不再 include/拷贝 ROMFS 假图。未运行任何生成/测试/lint/编译/打包/Git；PSV 采样与最终构建待父执行。

## Evidence
- 文件/关键 hunk：
  - `tools/mhxx/tex_gxm.py:1-205`：`block_grid`、`block_index`、`swizzle_level`、`unswizzle_level`、`verify_roundtrip`；profile `gxm-swizzled-bc-4x4-pow2-band-v1`。
  - `tools/mhxx/ubc_pack.py:198-205,451-475,2588-2622,2645-2656,2950-3000,3045-3055,3150-3200,3387-3393,3715-3730,3880-3895,3985-3995,4184-4187`：flag bit3=8；`nativeize_textures()`；`pack_blob` 拒 legacy linear；self-check/reverse 解 swizzle 回 linear；manifest 保留 raw/linear，加 `gxm_sha256/layout_profile`。
  - `src/platform/vita/gxm_scene.h:43-53,79-116,133-136,244-251`：v56 说明、`GS_TEX_FLAG_GXM_SWIZZLED 0x8u`、accessor。
  - `src/platform/vita/gxm_scene.c:228-258,1495-1590,1640-1650,1745-1780,2758-2776,2828-2838,3078-3094`：failure buffer、staged base+offset/减法 bounds/打印、仅 InitSwizzled、8x8 RGBA8 白 utility 256B、无 white 替换。
  - `src/platform/vita/aot_main.c:1-19,170-178,179-218`：v56 入口日志、`scene_failed()` 使用 `gxm_scene_last_failure()`。
  - `src/platform/vita/res_screen.c:1-34,138-152`、`res_screen.h:9-16`：移除 image include/拷贝，`res_screen_show` 组 lines 调 `show_lines` 并追加 `log: ux0:/data/mhxx/aot.log`。
- Layout/ABI：块网格 `bw=max(1,w//4),bh=max(1,h//4)`，`n=log2(min(bw,bh))`，`dst=interleave(y_low even,x_low odd)|((long_axis>>n)<<(2n))`；矩形长轴 band 连续；每块 8B/16B 原样拷贝，输出长度不变，`unswizzle_level` 严格逆。`GxmSceneTexture` 仍六字段（20 B），仅 flags bit3=0x8；Python `TEX_FLAG_GXM_SWIZZLED=8` 对应；C.h 由父重新生成。
- GPU/UI：`gs_tex_init` 只从已 `sceGxmMapMemory` 的 `s_blks[GS_IDX_PACK].base + data_offset` 取指针，`offset > blob_bytes || count > blob_bytes-offset` 拒绝，打印 base/blob/offset/count/data/end（旧 70500000+2BE000→707BE000 可核对）；任一 asset tex 失败记录 `rc/tex/阶段` 并返回失败；白块仅 8x8 RGBA8 256B 供可选 gizmo；gradient 未改。
- 未运行验证：未跑 `ubc_pack.py`、make/编译/lint/测试/打包/Git；仅只读 `grep/sed/ls/sha256sum`。`scene_pack_data.h` 未改，sha256 仍为父 manifest 的 `7511b791...`；`tex_blocklinear.py/res_screen_image.h/resource_check.c` 未改。编辑前 6 个文件字节数与父 manifest 一致。C/Python 静态检查由 edit 工具报告 clean，不作为构建验证。
- 需披露：授权文件发生纠正性二次 edit：`res_screen.c` 修首次注释闭合错误；`gxm_scene.h` 修 ABI 注释（“24 bytes”→“Six fields”）；`ubc_pack.py` 恢复 manifest key `source_and_linear_hashes` 并澄清 `parse_tex` 注释。未改授权外文件。

## Open questions
无。无需第二轮/授权外文件；请父用新 packer 重新生成 `scene_pack_data.h` 后做实机验证。
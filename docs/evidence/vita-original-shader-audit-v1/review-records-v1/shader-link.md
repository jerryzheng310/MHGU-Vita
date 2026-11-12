## Result
新重编目录已存在：`build/vita-gxp/original-shader-audit-v1/ui_menu_{v,f}.gxp` 与旧 `debug-ui-v1` 及 `debug_ui_gxp.h` 的 308/320 数组**逐字节相同**（VS sha256 `c54bb840…`，FS `68adc681…`；header `362fad5d…` 与 prepare manifest 一致）。所以不是 oldheader 过期，也不是 shacc_host.py 重编会改 GXP。

字段核完：sampler/uniform/output/attr reg 均无 API 违规证据。可证缺口在**原 VS 的代码生成形状**：它是 `float4 in_pos + mat4 + float2 TEXCOORD` 的 5 指令组合，不在 open-shacccg 已列 oracle-exact 的 standalone profiles，也不是 9-instruction `texture_v`；新 constant 对走已验证的 `clear_v/clear_f` 简单 profile，所以可见。原 3D 黑与 sampler unit 0 无关，最可能是该未验证 VS 的 matrix+UV 导出在 GPU 上未按预期执行；ProgramCheck/Create=0 只证明容器可接受。

## Evidence
- `gxp_info.py` 实测二进制：
  - VS `in_pos` cat0/type0/comp4/cont0/sem11 POSITION/semidx0/array1/res0；`in_uv` cat0/type0/comp4/cont0/**sem14 TEXCOORD**/semidx0/array1/**res4**；`mvp` cat1/type0/comp4/**cont14**/sem0/array4/res0。
  - FS `tint` cat1/type0/comp4/**cont14**/sem0/array1/res0；`tex` **cat2 SAMPLER**/type0/comp4/**cont0**/sem1/array1/**res0**；`texunit_flags[0]=0x1`。
- 绑定/上传一致：`gxm_scene.c:4020-4036` 按 GXP 查 reg（in_pos=0,in_uv=4），uv comp2/offset16/stride24；`:2596` `sceGxmSetFragmentTexture(...,0u,...)` 对应唯一 sampler res0/bit0；`:2532/:2547` 与 `:4113-4119` 上传 mvp 16/tint 4 floats，GXM getter 实测 64/16 B（v61 log `:310`）。UCHAR4 对 `s_fp`/`s_tri_fp` 相同（`:4045`、`:2876-2879`）。
- 新旧 GXP 对比：`sha256sum` 两对完全相同；`cmp` 无差异；prepare `manifest.json` 的 .cg/.gxp/header 哈希均匹配。
- UV varying：FS 参数表只有 tint/tex，无 `in_uv`；UV 只在 opaque varying 段。VS 32 B 内 `3f 00 00 00`、`00 10 00 06`（无 UV 的 cal VS 为 `0f…`、`…04`，多 2 word 与 float2 一致）；FS 36 B vs cal FS 20 B。`gxp_info` 不解码该段 semantic/precision，故 FS 侧 UV 尺寸/精度映射仍是 unknown；VS 输入语义与 `gxm_menu.c:858-904` 同契约（float2/offset16/stride24/comp2）。
- 代码生成缺口：open-shacccg `README.md:78-80` 的 oracle-exact 顶点 profile 是 standalone `float4 position`、`float4 position + float2 TEXCOORD`、`mat4*float4`；`:481` 的 `texture_v` 是 `float3 position + mat4 + float2 TEXCOORD`；`:382-386` 明说完整 `texture_v` 是 **9-instruction** 且逐 word 对过 known-good GXP。原 VS 是 **5-instruction** 的 float4+mat4+UV 组合，两者都不是；其 `18903081c011a200`（major 0x03 VMAD/VDP）被 `usse_fields.py` 判 unvalidated。`README.md:112/115` 明说 field-level USSE encoding 与 real-Vita validation 未实现。
- FS 的形状（`fa4407…`, `f8000940…`, 2×VPCK, `10a44786…`）与 README:490-497 的 `texture_tint_f` 验证 profile 一致（2 VPCK + V16NMAD）；但 README 同时声明未做 real-Vita validation，故 FS 也不是硬件已证。

**一个修复候选（未证）**：把原 `ui_menu_v.cg` 改成 README:481 的 `texture_v` 形状（`float3 in_pos` + `float4x4 mvp` + `float2 in_uv`，w 取 1），重编后确认 VS 变为 9-instruction oracle-exact stream，再上机验证。未编译/未上机前不称为根因或修复。

## Open questions
none
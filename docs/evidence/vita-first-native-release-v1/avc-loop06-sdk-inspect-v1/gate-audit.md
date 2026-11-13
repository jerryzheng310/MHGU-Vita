## Review

（只读审计；未改动任何文件，未运行 bash/Python/Git/编译/测试。本轮无 PSV 运行，结论仅来自代码+本机 VitaSDK 头文件。）

**Correct（已与 accepted 逐项对齐，非本 probe 新增）**
- attrs 布局/参数与 accepted 完全相同：`avc_probe_video.c:693-703`（in_pos F32×4@0、in_uv F32×2@16、stride 24）对照 `gxm_scene.c:3939-3953`；索引 `SCE_GXM_INDEX_SOURCE_INDEX_16BIT` 对应 accepted `gxm_scene.c:3951`。
- viewport `480/480/272/272/0.5/0.5` = `gxm_scene.c:3169`；BeginScene 同步对象 NULL + depth disabled；颜色面 A8B8G8R8/LINEAR/SCALE_NONE/32BIT/960×544/stride960 = `gxm_scene.c:4118-4121`；UBUF 0x4000 / USSE 0x10000 / HOST 0x10000 = `gxm_scene.c:270-272`；每次 Draw 新 reserve V/F 对并写 16/4 floats = `gxm_scene.c:2101-2136`（s_mvp_comp 被强制 16）。
- `avc_probe_video.c:342-355` 的 display-latch 本地拒绝与 accepted `gxm_scene.c:3339-3362` 同形，不是新增 expect。
- `avc_probe_video.c:832` 的 exact-bytes 门与 `avc_probe_main.c:105` 的 `PROBE_FRAME_BYTES`(960×544×4) 同源，不构成隐藏停止。
- 本地拒绝不会冒充 SDK rc：`avc_fail()` 置 rc=0 返回 `ERR_LOCAL`，main 打 `rc=3 last_sdk_rc=0x00000000`（`avc_probe_main.c:1112-1120`、`419-423`）。

**Finding P0** — `src/platform/vita/avc_probe_video.c:681-686`
`if (sceGxmProgramParameterGetComponentCount(p_pos) != 4u || ... != 2u || ... != 4u || ... != 4u) { return avc_fail("program-component-mismatch", 0); }`
证据：同一 GXP（VS c54bb840…/FS 68adc681…）在 accepted 路径只有非 NULL 检查（`gxm_scene.c:3930-3935`），attribute 仍写 2（`gxm_scene.c:3946`）而 HW 接受龙/地图/天空；accepted 对 `GetComponentCount` 只记录+WARN 后强制 16/4（`gxm_scene.c:4029-4043`），`gxm_menu.c:1079-1086` 只做 clamp，全仓无任何相等门。v5 实测 in_uv=4。本机 `psp2/gxm.h:1782` 对 `sceGxmProgramParameterGetComponentCount` 无单位/语义注释，无法证明 4 与 attr 4 相关，故不能换成别的期待值。
最小 one-file patch：删掉 681-686 整个相等块，保留 `674-680` 的 `PLAY uniform-components …` 日志作为唯一记录，不新增判据。

**Finding P1** — `src/platform/vita/avc_probe_video.c:746-760`
`sceGxmTextureSetMinFilter(&g_video.tex, SCE_GXM_TEXTURE_FILTER_POINT)` 被串进 rc 链，末尾 `avc_fail("texture-filter", rc)`。
证据：本机 `psp2/gxm.h:1135-1136` `min_filter : 2; //!< Min filter for a non LINEAR_STRIDED texture` / `mag_filter : 2; //!< Mag Filter (and Min filter if LINEAR_STRIDED texture)`；`gxm.h:1148-1151` 的 `linear_strided` 视图该位段是 `stride_low : 3 //!< Internal stride lower bits …`。即本纹理（InitLinearStrided）没有 min-filter 字段：该调用要么返回非 0（在 texture 已被接受后、任何 Draw 之前整包停），要么写 stride 低位。未在 PSV 观测过。
最小 patch（同一文件）：只把这一条设为记录不致命（`PLAY texture min-filter rc=… ignored=linear_strided`），保留 `texture-init` rc 致命检查与 mag/u/v 门；不猜任何 UV/flip/flag。

**Finding P2（仅记录，不改）**
- `:637` `program-backing` 的 memcmp 是与同一个头数组比较，不可能编码 308/320 尺寸期待；唯一实质条件是 %16 对齐（未文档化，v5 mod16=0 已满足）。
- `:640-651/687-689` mvp/tint 参数取自**原始注册程序**，accepted 取 `sceGxmVertexProgramGetProgram(s_vp)/(s_fp)`（`gxm_scene.c:4024-4027`）；头文件无相关约束，仅记录。
- `:718-727` 显式 blend（FUNC_NONE）vs accepted 主 FP 用 NULL 默认（`gxm_scene.c:3959-3962`，注释称 v57 起回退）；`gxm_menu.c:914-921` 已有同样结构，非 probe 独有，保留。
- 纹理格式 U8U8U8U8_ABGR 仍是颜色序选择（日志自标 `not_claimed_proven=1`），非拒绝门。

**Merge verdict: BLOCK**（仅因 P0；移除 681-686 后为 OK with notes —— P1 建议同批只放松 min-filter 一条）。合并前请由父会话自行跑现成构建/检查命令。
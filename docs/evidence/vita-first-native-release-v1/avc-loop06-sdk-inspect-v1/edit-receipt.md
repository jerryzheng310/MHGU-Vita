## Result
三文件各完成一次 edit（video.c 3 个 disjoint hunk，main.c 2 hunk，builder.py 1 hunk），无需第二次写。删除了两处臆造门槛（component 相等门、texture-filter 致命链），uniform 参数改由 `sceGxm{Vertex,Fragment}ProgramGetProgram` 后重新 `FindParameterByName` 取得，min filter 完全不调。仅静态读取与编辑，未编译/未运行任何命令。

## Evidence
- 父 GO：`build/vita-avc-abi-probe-v6/source-before/manifest.json`（`state: frozen before any v6 edit; GO issued ...`）
- **avc_probe_video.c:674-686** 现为 observed log + 新增 `PLAY uniform-size-policy gate=none observed_only=1 accepted_route=force_16_4`；删除原文：
  `if (GetComponentCount(p_pos)!=4u || GetComponentCount(p_uv)!=2u || GetComponentCount(p_mvp)!=4u || GetComponentCount(p_tint)!=4u) return avc_fail("program-component-mismatch", 0);`
- **avc_probe_video.c:732-766**（FP 创建之后）新块：`vp_prog_rt=sceGxmVertexProgramGetProgram(g_video.vp)`、`fp_prog_rt=sceGxmFragmentProgramGetProgram(g_video.fp)`，各自 `FindParameterByName("mvp"/"tint")`；log `PLAY uniform-rebind route=getprogram vp_prog=.. vp_prog_nonnull=.. fp_prog=.. fp_prog_nonnull=.. mvp_found=.. tint_found=.. mvp_ptr_same_registered=.. tint_ptr_same_registered=..`；仅两者皆 NULL 才 `avc_fail("program-param-missing",0)`，单个 NULL 回落到 674-680 已验非 NULL 的 registered param（避免 NULL 进 present）。present 仍写 16/4 floats（:947/:958 未动）。
- **avc_probe_video.c:774-797** 删除原文：`rc=sceGxmTextureSetMinFilter(...,SCE_GXM_TEXTURE_FILTER_POINT);` 起至 `if (rc!=0) return avc_fail("texture-filter", rc);` 的整条链；改为 `PLAY texture min-filter call=none reason=linear_strided_minfield_is_stride_low header=gxm.h:1135,1150`，mag/u/v 各自独立调用并各自 `PLAY texture <stage> rc=0x%08X`，非 0 时加 `fatal=0 continue=1 sampler_state=partial`（不停止），`texture-init` rc 门保留。
- `gxm.h:1135` `min_filter : 2 // Non LINEAR_STRIDED` 与 `gxm.h:1149-1150` `stride_low : 3` / `mag_filter ... (and Min filter if LINEAR_STRIDED)` 证实该位段语义；`gxm.h:1788` 有 `sceGxmFragmentProgramGetProgram`。
- **avc_probe_main.c:91** `PROBE_LOG_PATH ".../avc-abi-probe-v6.log"`；**:2100** `PROBE mhgu-avc-abi-probe-v6 started`。
- **tools/vita/build_avc_probe.py:57** `PROBE_NAME = "mhgu-avc-abi-probe-v6"`；其余 flags/6 sources 未动。
- 两处 C 编辑均返回 `✓ C/C++ clean`（静态解析）；`static_assert` 4 处仍在（:28/:30/:32/:62）；全仓已无 `program-component-mismatch`/`texture-filter`/`v5` 残留引用。

## Open questions
none
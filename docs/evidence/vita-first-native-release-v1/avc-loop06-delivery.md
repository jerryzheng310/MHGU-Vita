# LoopProbe06：去掉两处臆造的 presenter 门槛

v5 实机已证明第 5 版的对齐修复生效：两块 16 字节对齐的程序副本 `mod16=0`、与原 308/320 字节完全一致，
VS/FS `sceGxmProgramCheck`、`RegisterProgram`、`FindParameterByName` **全部 rc=0**。黑屏不再来自 GXM 或解码，
而是我们自己加的两处未证条件。用户回传“依旧黑屏”，原日志保存在 `avc-loop-psv-capture-v5b/`（前一次同名尝试因脚本 KeyError 失败，目录保留不复用）。

只读门槛审计（`avc-loop06-sdk-inspect-v1/gate-audit.md`）逐项比对已验收 Scene64，只找到两条：

1. **参数分量数相等门（P0）**：播放器要求 `in_uv` 必须是 2 分量，实机 GXP 报 `in_pos=4 in_uv=4 mvp=4 tint=4 tex_unit=0`，
   于是 Draw 前本地拒绝（`rc=3 last_sdk_rc=0`）。同一份 shader（VS `c54bb840…`／FS `68adc681…`）在
   `gxm_scene.c:3930-3935` 只要求参数非 NULL，`:4029-4043` 对分量数**只记录并 WARN，随后仍按 16/4 上传**；
   本机 `gxm.h:1782` 也没写该返回值的语义。故该相等门属臆造，已删除，只保留观测日志
   `uniform-size-policy gate=none observed_only=1 accepted_route=force_16_4`，不换成别的猜测值。
2. **LINEAR_STRIDED 的 min filter（P1）**：`gxm.h:1135` 说明 `min_filter` 只属于非 LINEAR_STRIDED，
   `:1149-1150` 显示该位段在 LINEAR_STRIDED 视图里是 `stride_low`；继续调用可能返回错误，也可能改写 stride 低位。
   现在**完全不调** `sceGxmTextureSetMinFilter`，mag/u/v 各自独立记录 rc，非 0 只记
   `sampler_state=partial fatal=0 continue=1`（不假装成功，也不再整包停）；`texture-init` 的真实 rc 仍是致命门。
   不读 SDK 私有 control word，不做位段推断式断言。

另外把 `mvp`/`tint` 参数改为与已验收路线一致：VP/FP 创建后用
`sceGxmVertexProgramGetProgram`/`sceGxmFragmentProgramGetProgram` 再查（`gxm_scene.c:4021-4031`），
并记录两处指针与注册程序所查指针是否同一；单侧为 NULL 才回落到注册程序结果，NULL 不会进 `present`。
其余（对齐副本、矩阵期提前显示、三组输入／PTS／guard／全字扫描／Stop、批量日志、时钟、循环、START、资源根、
几何/视口/每次 Draw 的新 V+F uniform 预留对、扫描输出与 owner）**未改**。

## 交付

- 程序：`build/vita-vpk/avc-loop-probe-v6/MHGU-AVC-LoopProbe06.vpk`。
- **资源包不变、无需重传**，根仍 `ux0:/data/mhxx/data/native/probe-avc-v1/`。
- 日志：**`ux0:/data/mhxx/avc-abi-probe-v6.log`**；v1–v5 保留，同名旧 v6 先复制／改名，禁止覆盖。

预期：首个合格解码帧即尝试出画面（约 0.1 秒量级，来自 v5 实测节拍，不是验收值）。
三组测量结束后才进入按源 PTS 的循环，因此**循环仍需再等几分钟**：v5 无显示时实测约 64 ms/AU，
三遍 1535 AU 约 5 分钟；矩阵期开启显示后总时长还会增加，此期间画面已可观察。
同时记录：显示开启时的 `HEARTBEAT elapsed_us` 含 present 成本，**不能当作纯解码吞吐**。

## 验收边界

6 TU 严格 SDK 编译／链接 0 warning、两改动文件主 LSP clean、ELF 已无 `program-component-mismatch`/`texture-filter` 字符串、
原 GXP 字节 SHA 未变、`vita-elf-create`/`vita-make-fself`/VPK CRC 与 SFO 非标题字节全等检查通过；
TITLE_ID 仍 `MHGU00071`，仅 TITLE/STITLE 改 `MHGU Vita AVC Probe0006`。
审查依据＝只读门槛审计 + 父亲自读最终 hunk（本次机械性门槛删除未再派第二个子代理复审）。

**尚非实机结论**：画面是否出现、颜色序、上下方向、AVC 完整排空、CG 音画同步、菜单与可玩首版仍未验收。
子任务违规史继续保留（v4 未授权二次编辑删 2 行断言；v5 捕获脚本首次尝试失败）。

精确 SHA：`avc-loop06-artifact-inspect-v1/summary.json`。

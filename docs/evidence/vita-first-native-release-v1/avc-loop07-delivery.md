# LoopProbe07：用一次性绘制阶梯隔离 `0x805B001F`

v6 实机把问题压到一处：`BeginScene rc=0` → `sceGxmDraw rc=0x805B001F` → `EndScene rc=0`。
之前的 shader 校验、注册、参数查找、uniform 重绑定、纹理 `InitLinearStrided`、mag/uaddr/vaddr **全部 rc=0**，
硬解与像素写入不受影响。该返回码在本机 SDK、`vitasdk/vita-headers` master 与 psp2sdk 中都没有定义
（公开最大为 `0x805B001A`，另有 `0x805B0027`），所以无法靠读头文件判定含义，只能实机隔离。

本版在**同一次 present 内只跑一次**的四变体阶梯（`avc_probe_video.c`）：每个变体都真实走完
`BeginScene → 绑定程序/视口 → 预留并写 V16/F4 → 顶点流 →（按需绑纹理）→ Draw → EndScene → Finish`，
各自记录 `variant / draw_rc / end_rc`，失败仍走原 `scene-abort` 语义，不产生合成成功。

| 变体 | 差异 | 能排除什么 |
|---|---|---|
| `V1_strided_tex` | 与 v6 完全相同（`InitLinearStrided`＋staging） | 基线复现 |
| `V2_no_tex` | 完全不调 `SetFragmentTexture` | 是否是该纹理状态触发 |
| `V3_linear_tex` | 同一指针/尺寸/格式改用 `InitLinear(mip=1)`（数据本就紧凑 960×4） | 是否 LINEAR_STRIDED 布局被拒 |
| `V4_strided_othermem` | 仍 strided，但数据换成另一块 2 MiB CDRAM 扫描输出 | 是否 staging 那块映射不被 GPU 接受 |

采纳规则严格：**只有 `V1` 或 `V3` 成功才可采纳**（真正承载视频纹理），后续帧复用该 Init 方式并继续发布；
`V2`/`V4` 即便 Draw 成功也只记 `diagnostic_only=1 publish=0 picture=not_video`，不发布、不算显示成功。
两者都失败 → 显示 disabled、不重试、owner 保留至进程退出，与原行为一致。`frames` 只在 publish 成功后自增。

父已通读 `avc_scene_draw` / `avc_ladder_run` / `present`：阶梯每变体真实成对 Begin/End、Finish 仅在成功后、
诊断变体不会发布、失败保留真实 rc。子代理提出的“presenter 看不到 main 的 `g_stop_all`”**父裁决为保持现状**：
阶梯固定四次场景、main 在前后检查停止位，不为诊断引入跨 TU 耦合。

## 交付与判读

- 程序：`build/vita-vpk/avc-loop-probe-v7/MHGU-AVC-LoopProbe07.vpk`；**资源包不变、无需重传**。
- 日志：**`ux0:/data/mhxx/avc-abi-probe-v7.log`**；v1–v6 保留，同名旧 v7 先复制／改名。
- 阶梯在 case A 首个有效输出后的第一次 present 触发，所以若 V1/V3 有一个可用，画面应在约 0.1 秒量级出现；
  之后进入按源 PTS 的循环仍需等三组测量（数分钟）。
- 若仍黑屏，日志里的四条 `PLAY ladder variant=...` 会直接指出是哪一类状态被拒，下一版做定点修复。

6 TU 严格 SDK 编译／链接 0 warning、两改动文件主 LSP clean、`vita-elf-create`／`vita-make-fself`／VPK CRC 与
SFO 非标题字节全等检查通过；TITLE_ID 仍 `MHGU00071`，仅标题改为 `MHGU Vita AVC Probe0007`。
过程记录：`avc-loop07-velf-v1` 因父未提前创建输出目录而失败（保留不复用），补目录后 `velf-v2` 成功。

**不是**实机显示／颜色／方向／排空／CG 音画／菜单／可玩首版验收。
精确 SHA：`avc-loop07-artifact-inspect-v1/summary.json`。

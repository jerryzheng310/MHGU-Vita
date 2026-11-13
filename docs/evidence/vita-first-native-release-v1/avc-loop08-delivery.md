# LoopProbe08：程序内存位置 + 深度面两条假设一次跑完

v7 实机（真机日志 `avc-loop-psv-capture-v7/`）：四个变体全都在 `sceGxmDraw` 得到同一个 `0x805B001F`，
**包括完全不绑纹理的 V2**；BeginScene／Reserve／SetUniformDataF／SetVertexStream／SetFragmentTexture／EndScene 全为 0。
所以纹理对象、纹理布局（strided vs linear）与“纹理数据所在内存块”都不是触发源。
模拟器那份日志另存为 `avc-emulator-vita3k-capture-v1/`：Vita3K 报 `Avcdec rgba output is not implemented`，
它跑不了这个探针，不能当硬件证据；那份 0 字节的 `avc-abi-probe-v7.log` 也据实记录为“无可判读内容”。

父先前两条前提的核对结果：

1. **“缓存 vs uncached”是父的误判。** `psp2common/kernel/sysmem.h:47-48` 给出
   `USER_RW_UNCACHE=0x0C208060`、`USER_RW=0x0C20D060`；v7 实机日志里 staging/verts/indices/ubuf/vusse/fusse 打印的正是 `0x0C208060`。
   也就是说这些块本来就是 uncached，与已验收场景一致，v8 **没有**因此改任何分配类型。
   执行子代理在动手前核对了当前分配类型并停下来回报，没有按错误前提改代码。
2. **剩下一条结构性差异：GXP 程序副本的位置。** v5 起两个程序被 memcpy 到进程 `.bss`；
   `ProgramCheck`／`RegisterProgram`／`CreateVertex/FragmentProgram` 都是 CPU 侧读程序，
   而 `sceGxmDraw` 才是 GPU 第一次读这些字节。已验收场景注册的是 `.rodata` 里的程序（加载期写入，不会有运行期脏缓存行）。
   v8 把两个副本改放进 4096 字节 `USER_RW_UNCACHE` 块（VS 在 offset 0、FS 在 512，均 16 对齐）并 `sceGxmMapMemory(READ)`，
   原 BSS 数组删除（ELF `nm` 已确认不再有 `g_prog_vs/g_prog_fs`）。
   `%16` 校验、与 `debug_ui_*_gxp` 的全长 `memcmp`、失败 fail-local、原日志字段全部保留，只把 `storage=` 改为真实值。
3. **另一条候选是深度面。** 已验收场景始终使用真实 S8D24 tiled 深度（`gxm_scene.c:4161`），
   其硬件接受的校准三角还显式设 Front/Back `DepthFunc=ALWAYS` + `DepthWrite=DISABLED`（`gxm_scene.c:2825-2840`）；
   本探针一直传“禁用深度面”。v8 增加可选真实深度块（分配／映射／init 各自记真实 rc；任一失败只把 W2 跳过，presenter 继续，owner 保留）。
   已验收 v64 实机日志里同一 shader 对 `in_pos=0 in_uv=4`、`mvp=4 tint=4`、`drawRc=0x0`，
   故 attribute 布局与程序对本身不是 v7 的触发源。

## 一次性阶梯（3 个变体）与判读

| 变体 | 配置 | 是否可采纳 |
|---|---|---|
| `W1_baseline_disabled_depth` | 新程序块 + 禁用深度面（基线） | 可 |
| `W2_real_depth` | 新程序块 + 真实 S8D24 tiled 深度 + `ALWAYS`/写关闭 | 可 |
| `W3_no_uniform_write` | 照常 Reserve 两个 default UB，但跳过两次 `SetUniformDataF` | 仅诊断，`publish=0` |

判读写进代码注释：**W1 成功 → 程序内存位置是原因；W1 失败且 W2 成功 → 深度面是原因；两者都失败 → 两条假设都排除**，不再凭理论加改动。
只有真正携带视频纹理的 W1/W2 可被采纳并发布画面；W3 永不算显示成功。全失败则显示 disabled、不重试、owner 保留到进程退出。

## 交付

- 程序：`build/vita-vpk/avc-loop-probe-v8/MHGU-AVC-LoopProbe08.vpk`；**资源包不变、无需重传**。
- 日志：**`ux0:/data/mhxx/avc-abi-probe-v8.log`**；v1–v7 保留，同名旧 v8 先复制／改名（上次已出现 `avc-abi-probe-v7_1.log` 这种情况）。
- 若有画面，仍在 case A 首个有效输出后的第一次 present 出现；按源 PTS 的循环要等三组测量跑完（数分钟）。
- 请把日志中的 `PLAY ladder ...` 全部带回（哪怕仍黑屏）。

## 验收边界

6 TU 严格 SDK 编译／链接 0 warning、两改动 C 文件主 LSP clean、`nm` 确认旧 BSS 程序数组已消失、
原 GXP 字节与冻结图形文件 SHA 未变、`vita-elf-create`／`vita-make-fself`／VPK CRC／SFO 非标题字节全等检查通过；
TITLE_ID 仍 `MHGU00071`，标题改为 `MHGU Vita AVC Probe0008`。
过程如实保留：`sdk-v1` 构建与其 inspect 尝试发生在第二次授权编辑之前（父侧并发，判定为过期产物，不重跑不改写），交付用 `sdk-v2`／`self-v1`。
**不是**实机显示／颜色／方向／排空／CG 音画／菜单／可玩首版验收。
精确 SHA：`avc-loop08-artifact-inspect-v1/summary.json`。

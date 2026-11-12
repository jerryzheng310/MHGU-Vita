# Scene63：uniform绑定候选已撤回（确认引入回归）

**不要继续使用Scene63。** 实机日志确认mvp/tint的containerIndex均14，新helper却把14拒绝为越界，第一帧主动失败。
这是父未核实默认容器语义就改绑定的错误，不是新的SDK／文件系统问题。以下实现描述保留作失败历史，不是当前规范。
精确撤回及原始日志见[v63回归记录](v63-regression-capture-v1/README.md)；三源码已逐字恢复v62实际盘面，不发重命名新包。

## 目标与已知事实

目标是修复实机黑屏。v61/v62 已在真机确认：绿 2D 转移标记、自写无 uniform／无纹理青三角都可见且回读匹配。
这些控制证明独立路径可工作，不等价于排除原程序的全部状态／数据问题；原场景肉眼仍黑且采样未见其覆盖，不能扩大成全帧零像素。
此前把候选硬缩成uniform／纹理两类并直接猜容器0为default，超出了证据。

## 历史实现（以下错误绑定路径已全部撤回）

1. 新增唯一 uniform 绑定 helper，替换原 mesh／actor／bones／sky／gizmo 各路径上的
   `Reserve → SetUniformDataF → SetDefaultUniformBuffer` 三段序列（14 个调用点）。
   helper 每次向 SDK 查询 `sceGxmProgramParameterGetContainerIndex(param)` 的**真实值**，
   frame0/60 打印 containerIndex／arraySize／type／resourceIndex。
2. `containerIndex == 0`：保持 v62 完全相同的 default-UB 三步路径，不改变 GPU 读取位置。
   `containerIndex != 0`：把同样的 float 写入本渲染器自有的 UB 槽（UBUF 块尾页，
   从 patcher 池结束处 0x4000 起；14×64B 顶点槽 + 14×16B 片元槽），
   再用 `sceGxmSetVertexUniformBuffer`／`sceGxmSetFragmentUniformBuffer` 按该 container 绑定。
   两条 rc 都真实记录，非 0 返回给原调用点，沿用原有 abort，不会在没有 uniform 的情况下静默 Draw。
3. `GS_UBUF_BYTES` 0x4000→0x5000：patcher 池仍是原来的 0x4000（`pp.bufferMemSize = GS_UBUF_PATCHER_BYTES`），
   新增 4KiB 尾页只放自有 uniform 槽；运行时打印 `sceGxmShaderPatcherGetBufferMemAllocated()` 与不重叠判定，
   重叠时拒绝写入而不是覆盖。
4. 判别控制：中心 (476,268) 64px 青色三角，使用**原 s_vp** 链接现有恒色片元 `calibration_tri_fs_gxp`，
   identity mvp 走同一个 helper。它只回答“原顶点程序 + uniform 交付是否工作”；
   失败只禁该控制，不影响原 55 Draw、青三角和绿块。顶点在 overlay 608..680／688..694，布局判定已含。
5. frame0/60 提交数 55→57（+2 为两个校准控制）。stamp v63，startup 明确校准非原版验收。

未改：原 GXP 字节、原 CG、绿 Fill／probe／双 buffer／四 ring／相机／资产／1 MiB PB、
stencil／region／viewport／clip 策略、原 55 Draw 顺序与数量。

## 已作废的判读假设

“container0等于default、非0必用显式槽”“画面出现即确认uniform是根因”均未经充分核实，不能继续采用。
实测container14触发了我方本地拒绝，尚未走到Draw，故这个失败不能用于归因原VP／FP哪一侧。
此外自有UB按container复用单槽，未完成in-flight每draw数据版本的生命周期论证，不能只改一个容器判断再重发。
必须先回到受控v62基线，停止叠加绑定猜改。

## 正式主机记录

`archive-v1`、`link-v1`、`elf-create-v1`、`make-fself-v1` 均 rc0；414 对象与 entry 零警告，
轻量 ELF 仅三个图形对象、无强未定义。`vpk-v1` **rc3 保留**：父写的 gate 字符串与源码字面量不符
（`own UB vertex container=` 实际是 `own UB %s container=`），不是代码或打包缺陷；
`vpk-v2` 用正确字面量在未存在输出路径重新运行并 rc0，旧失败目录未清理、未复用其输出。

`source-contract-v1` **rc1 保留**：父的断言匹配到注释中的 `pp.bufferMemSize = 0x4000` 文本，
不是实际赋值；`source-contract-v2` 改为匹配真实赋值语句后通过，源码未因此改动。

LSP 本轮未作为闸门使用（前几轮多次超时），以独立严格 Vita 交叉编译为准。
完整 v56 asset blob、两个自写 GXP 与新 header 的 hash／字节一致性均实际比较通过；原 GXP 与生成 header 未改。

## 产物

- `build/vita-vpk/experimental-v104/MHGU-Scene63.vpk`，12,563,358 B，TITLE_ID `MHGU00071`。
- SHA-256 `78a0137b220b2588ccbb909f1d8d62664cb6340fbc314acca724aceff1e3351f`。
- 详细产物见 `artifact-inspect-v1/summary.json`，源码／ELF／归档 hash 见 `final-receipt-v1/`。

**实测结果：containerIndex均14，v63本地拒绝导致SCENE FAILED，候选已撤回。**
原包、主机成功记录及失败记录均保留；它们不证明API绑定语义正确。当前源码恢复v62，原场景黑屏仍未修好。

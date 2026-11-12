# v63 确认回归，撤回候选并恢复v62受控基线

用户报告实机SCENE FAILED、模拟器黑屏。原始PSV日志、SHA／mtime及实际盘面快照出处保留在同目录provenance。

关键原文：

- `mvp: containerIndex=14 arraySize=4 type=0x0 resourceIndex=0`
- `tint: containerIndex=14 arraySize=1 type=0x0 resourceIndex=0`
- `sky containerIndex=14 outside SCE_GXM_MAX_UNIFORM_BUFFERS=14; no upload`
- `frame 0 local refusal`，随后`scene not shown: result=1`。

这是**本项目v63新helper主动拒绝第一帧**，不是新的SDK错误，不是文件系统、资源缺失或原黑屏症状的证据。
父把“默认容器是0、非0必须显式绑定”的未经核实假设当作修复依据，错误地把14拒绝为越界。
`SCE_GXM_MAX_UNIFORM_BUFFERS=14`只提供显式buffer数量，不能把参数container标签直接当显式slot数组下标。
此前已存在container14的元数据线索却未用于拦截这次改动，父代码审查失误；主机编译／链接／ZIP通过不证明API语义正确。

候选还有未完成的安全论证：每个stage/container复用同一个静态UB slot，未按in-flight Draw保留独立MVP／tint版本。
因此不允许只把14硬改到另一分支就宣称修复。v63整项绑定改动和中心控制撤回，不叠加新猜改。

## 精确恢复

`withdraw-v63-source-v1/restoration.json`记录：

- 修改前先保存当前真实3源码及文档byte／SHA／mtime；核对3源码与v63 receipt一致，确认没有夹带用户后续WIP。
- 父明确GO，将3源码逐字恢复自v63编辑前的实际磁盘副本，不用Git reset、不回滚整个仓库、不删历史。
- 恢复v62原uniform路径、0x4000 patcher池；删除v63统一绑定helper、自有UB尾页、中心判别三角及其FP。
- v62两个已在实机确认可见的控制、原55Draw、原shader／资产／相机原样保留。
- 未生成或重命名新VPK；原Scene63包与全部失败证据保留但撤回，不再推荐安装。

可覆盖装回的既有受控包：`build/vita-vpk/experimental-v103/MHGU-Scene62.vpk`。
SHA-256 `1c8a8f99e74a7c767ae9704a8a749cb8e2b108b98a835e53689055e62cca3b59`，父已重新核对。

**恢复的是“青三角和绿块能显示、原场景仍黑”的已知状态，不是原场景修复。**
后续必须先核实uniform容器语义及每draw数据生命周期，再考虑任何绑定修改；本轮不再发布修复猜包。

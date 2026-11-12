# Scene61：修正校准Fill请求格式

## v60 实机结果与边界

用户明确“实机依旧是全黑，没看到绿色块”。原始v60日志及SHA／mtime保存在`capture-v60-v1/`。

- `GPU fill rc=0x805b0009 finish=0`，随后marker被禁用，未执行控制块Copy，因此**正向校准没有成立**。
- SDK `gxm.h:28`将该码定义为UNSUPPORTED。这是当次RAW32 Fill请求被拒，不能据此将全部TransferFill操作或LCD判定为不工作。
- f0/f60天空CPU VB为准确单位矩阵、FB四个float1，参数F32；只能证明CPU上传快照，不证明GPU消费。
- 没有成功写入绿色的前提下，“看不到绿色”不是“绿色已在目标内存但显示不出”的证据。

## 唯一行为变化

`gs_calibration_pre_present()`的Fill格式由`RAW32`改为`U8U8U8U8_ABGR`（请求值`0x00060000`），与
颜色目标`SCE_GXM_COLOR_FORMAT_A8B8G8R8`一致。GPU Fill日志明确这是requested格式，不冒充驱动返回的读数。

所有Copy仍RAW32原样；颜色字FF00FF00、x896,y0、32×32、stride3840、错误处理、Finish栅栏、pending、
发布前BACK所有权、哨兵、1024回读、原576采样窗和uniform快照全不变。不加格式自动重试或CPU代画。
模型、贴图、shader、相机、stencil、clip、ring配置和PB大小不改。

## 主机证据

`v61-source-contract-v1`核对两个Copy调用逐字相同、资产与GXP／provider未变；
`v61-archive-v1`、`v61-link-v1`、`v61-elf-create-v1`、`v61-make-fself-v1`、`v61-vpk-v1`、`v61-artifact-inspect-v1`均rc0。
414对象及entry零警告，只有三个图形归档成员、无强未定义或游戏表／生成代码。LSP为2文件确认、1超时，非全LSP通过。
完整v56 blob的SHA实际比较及ELF包含检查通过，ZIP CRC及内eboot一致，SFO只标题变化，ID仍MHGU00071。

- 包：`build/vita-vpk/experimental-v101/MHGU-Scene61.vpk`，12,558,401 B。
- SHA-256：`f7ccbc419e4beca627e9d3fccbbaf84df1848007433d90f2c6b3ae348929de33`。
- 产物详情：`v61-artifact-inspect-v1/summary.json`；源码及报告：`v61-final-receipt-v1/`。

出包时尚未有ABGR Fill实机结果；后续用户已确认绿块可见，f0/f60 Fill/Finish0、1024/1024回读绿色且sentinel0。
见[原始实机正向记录](capture-v61-v1/README.md)。**2D transfer／该控制块回读／实际显示闭环已成立，但原3D场景仍全黑**。
不能把它当作3D shader或游戏功能通过。下一步收敛3D链路，暂不再改文件系统或LCD缓冲；判断边界仍按[校准说明](README.md)。
原v60失败及所有旧包保留，不将本次主机成功改写为旧Fill支持。

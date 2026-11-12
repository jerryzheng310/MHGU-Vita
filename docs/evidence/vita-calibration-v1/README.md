# Scene60 正向校准包（非游戏画面验收）

## 授权与目的

用户明确“优先做校准包”。v59的PSV全黑、模拟器正常，却同报576清屏采样，
因此先校准测量通道，不再凭旧回读直接认定实机零fragment或排除显示链路。
原始成对日志见[上一轮](../vita-raster-hardware-v1/v59-pair-capture-v1/README.md)。

## 本次唯一新增机制

- 每帧EndScene成功及GXM Finish之后、当前BACK首次SetFrameBuf之前，用真实GPU TransferFill在
  `x=896,y=0,width=32,height=32`写入RAW32字`FF00FF00`（亮绿，右侧留32像素）。不CPU画色块，不写已发布front。
- Fill后TransferFinish必须0才允许发布；失败保留pending并停止该帧，走既有teardown quiesce／retain。
  Fill本身失败但Finish0则只禁用标记，明确unavailable，不伪造像素，不用fallback。
- frame0/60把这块32×32区域Copy至原有4KiB UNCACHED probe。目的缓冲先写`A55AA55A`哨兵，仅用于识别未写数据，
  不修改颜色buffer。只有Copy与Finish均0才统计1024真实u32，输出green／sentinel／other、hash及代表值。
- `calibrated=all1024green`只表示此控制块通过回读；**不是3D shader／原版UI／游戏功能通过**。
- 原576采样窗x=0/476/952不与x896..927标记相交，原观测仍保留；共享probe顺序执行，无额外GPU内存块。
- frame0/60天空uniform上传16/4且绑定成功之后、实际Draw之前，仅CPU memcpy记录真实VB/FB位模式和地址，
  default uniform size打印原始SDK数值，不猜单位、不因模拟器getter0拒绝，也不说CPU快照证明GPU已收到。

双CDRAM、交接、退出所有权、四ring UNCACHED、SDK默认opaque、1MiB PB、相机、模型、UV、绑定和GXP均不再改动。
启动无额外blackout，未加入stencil／clip／region／viewport-enable写入，不新建shader或测试工程。

## 观察与判读

覆盖安装同ID `MHGU00071`，退出旧程序后运行；观察**右上角靠边是否出现绿色小方块**，保留约10秒后取含v60启动段的完整日志。

- 绿色可见且回读all1024green：GPU transfer写入／回读与该控制块的显示有正向证据，仍不能据此验收3D场景。
- 回读all1024green但肉眼没有绿色：内存观测与实际显示未闭合，继续查呈现／存储／显示所有权，不直接定罪shader。
- 回读不是全绿、哨兵残留或API错误：校准通道未通过，不能继续用旧清屏采样推导光栅事实。
- GPU Finish错误会拒绝发布并保存真实错误；不要把错误屏或标记本身说成原场景通过。

## 正式主机记录

`source-contract-v1`、`archive-v1`、`link-v1`、`elf-create-v1`、`make-fself-v1`、`vpk-v1`检查rc0。
414对象及entry零警告；轻量ELF仅三个图形对象，无游戏表／生成代码／强未定义。
LSP为2文件确认无error、1文件超时未确认，不声称三文件均LSP通过。

`artifact-inspect-v1`的ZIP CRC、内eboot一致、SFO仅TITLE/STITLE变更、完整blob包含检查实际通过；
其中hash断言被错误条件跳过，**不用于同一性验收**，原记录不改写。
父在独立`asset-identity-check-v1`实际执行64位hex SHA-256比较及全blob匹配，确认v56资产仍为
`d1ccec9f60f6336f93c66b187260026a4784b40b87f5333df79475b2509a7454`，未复用该缺失闸门。

原writer管理缓存丢失且无最终文本回执；从保留session恢复并核实三次edit均成功，没有重跑实现。
`recovered-writer-v1`与`writer-mutation-check-v1`保存原始记录；父保存新实际盘面、fresh GO后独立复核，
只修正一处失败日志中错误的“scene continues”措辞，未改变行为。最终源码hash及复核见`final-receipt-v1`。

## 产物

- `build/vita-vpk/experimental-v100/MHGU-Scene60.vpk`，12,558,378 B。
- SHA-256 `d79826eeef36a931b153d052cacbb457266700732055998eeca2d851e371502e`。
- eboot 19,611,650 B；VPK内用ZIP Deflate压为12,557,785 B，安装解压后运行，非运行时ZIP读资源。
- TITLE_ID不变，SFO模板来自实际Scene59 ZIP。详见`artifact-inspect-v1/summary.json`。

**实机校准尚未执行；黑屏根因仍未确认。不得把本次主机构建通过写成绿色标记或原版场景已在PSV显示。**

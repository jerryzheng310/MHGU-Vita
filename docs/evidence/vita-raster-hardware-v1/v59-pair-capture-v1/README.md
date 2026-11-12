# v59 PSV／模拟器成对原始记录

用户：PSV“依旧全黑”，`debug/aot.log`；模拟器“正常显示”，`debug/aot1.log`。
两份实际文件、SHA-256、mtime、抽取原文见`provenance.json`，不覆盖原件或旧capture。

| 记录 | PSV | 模拟器 |
| --- | --- | --- |
| 版本 | v59 | v59 |
| 用户可见结果 | 全黑 | 正常显示 |
| Draw f0/f60 | 55/55成功，318673 indices，sky1次6索引 | 相同 |
| ProgramCheck | VS/FS均0 | 相同 |
| colour clip | 0,0..959,543 enabled1 | 0,0..0,0 enabled1 |
| USSE allocated | 224 /384 | 0 /0 |
| probe f0/f60 | 576清屏像素、hash997a9ac5 | **相同** |

## 推断修正

正常显示的模拟器也报告清屏采样，说明当前原始内存回读与模拟器实际renderer图像之间没有已验证的一致性。
可能为模拟器TransferCopy只读CPU backing而不resolve host GPU image；**未检查模拟器实现，不能当已证明原因**。
实机回读同样需要正向通道验证；不能仅凭这组数就认定实机零光栅输出，或彻底排除显示／颜色存储链路。
此前“天空没有写入采样区”应限定为**此通道未观察到改写**，不扩大为实际整个颜色buffer／GPU执行事实。

v59四ring UNCACHED没有解决实机黑屏，缓存不是已确认唯一根因。没有据此再改相机、shader、stencil或参数缓冲。

## 后续只读复核

`../v59-followup-records-v1/`原样保留三份报告，但以下强断言不采纳：

- 浮点调用与本机SDK预编译调用方一致：viewport实参使用s0–s5，无链接mismatch屏蔽；不改ABI flags。
- 本机调用参考存在相同S8D24／NULL stencil、无额外stencil setter的可用路径；未设stencil不等于默认NEVER。
- common-state报告将模拟器称为“no-color”，与用户正常显示证词冲突；拒绝这个判定，也不因USSE分配getter为0拒绝模拟器。
- default UB真实内容和交付仍缺运行时观测；但不是已证明错误。ProgramCheck0也不证明硬件执行。
- 不采纳直接复制depth后把全background当无fragment的建议：packed格式、存储模式、通道校准和观察时点均需先闭合。
- PB当前1 MiB，SDK default16 MiB；最小合法值不证明本场景容量足够，但无溢出证据，不能宣称PB-OOM并盲增。
  原始PB报告越界执行只读Git及扩大文档查找，违反父独占Git／限定读取范围；保留该偏离，不据其历史相关性证明单因素因果。

此前follow-up steering在子任务完成后未被消费，失败通知保留；不冒充任务已完成颜色存储／heartbeat契约核对。

**本轮没有新渲染源码修改、没有新VPK、没有功能通过结论。**

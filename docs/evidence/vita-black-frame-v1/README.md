# Scene57 纯黑与 Scene58 显示交接修正

## 实际观察与尚未确定的根因

`capture-v1/`保存用户PSV v57日志及hash/mtime。用户进一步明确“纯黑，右上角没有图标；模拟器正常”。
日志中46张纹理初始化均0、CDRAM颜色申请成功、未报告显示提交错误；CPU帧计数到19260，输入仍响应。
**循环计数和SDK零返回码不是可见画面证明**，v57仍是实机失败，不改判。

只读审查确认SDK关键struct字段为固定宽整数／指针，未发现short enum导致的这些结构ABI错位。
MVP元数据comp4×array4，C实际上传16 float；tint4、sampler0、stride24与已嵌入GXP匹配。
这只说明元数据／上传约定一致，不证明GPU微码执行或像素正确；shader未重编、字节未改。

确定的显示所有权风险：旧代码清空、绘制并发布同一个颜色buffer，下一帧又清空同址；
可能改写LCD正在使用的前台。这个风险需要修，但**没有证据断言它是纯黑的唯一根因**。

## Scene58 范围

- 两块CDRAM，各2 MiB、各自colour surface；只清空和绘制back，完成交接才允许复用旧front，无单buffer回退。
- 保留同步阻塞GXM Finish，SetFrameBuf NEXTFRAME后WaitSetFrameBuf并查询IMMEDIATE参数；
  仅一次额外vblank等待／查询可用于未匹配交接，仍不匹配即local拒绝，不把它伪装为SDK错误码。
- opaque fragment显式设置colorMask ALL、color/alpha func NONE；不把NULL默认值断言为已证根因。
- 只在frame0/60，GPU transfer将9个8×8窗口拷到独立32×32 UNCACHED 4 KiB块；TransferFinish成功后，
  只统计实际写入的24×24=576像素（完整u32等于1E1E1E1E／黑RGB／其他）、hash与代表值。
  未写padding不统计；centre对应源屏中心。探针失败明确不可用，不输出伪造样本、不作CPU替代渲染。
- 记录colour surface地址／stride、sky就绪、requested/current framebuffer参数。query值按API记录，不扩大为光学显示验收。
- 显示等待失败不交换buffer；退出先请求blackout、等待并记录结果。transfer未能静止时保留源colour和目的probe；
  未能blackout时保留可能被扫描colour。unmap/free或borrow结束失败保留真实所有权，不假报释放。
- 纹理工具、生成header及完整18,993,152 B v56 native pack的hash不变；不改UV、绑定、pose、相机或GXP。

## 正式主机证据

| 目录 | rc | 内容 |
| --- | ---: | --- |
| `source-contract-v1` | 0 | 资产／header未变、576个唯一有效采样位置及centre索引核对 |
| `archive-v1` | 0 | v125完整414对象，compilerRc全0、warning0 |
| `link-v1` | 0 | 轻量仅三个图形对象，无game表／生成代码，entry零警告 |
| `elf-create-v1`、`make-fself-v1`、`vpk-v1`、`artifact-inspect-v1` | 0 | SELF、字符串闸门、ZIP CRC、内eboot一致、仅SFO标题改变 |

新包：`build/vita-vpk/experimental-v98/MHGU-Scene58.vpk`，12,554,037 B，TITLE_ID `MHGU00071`。
SHA-256 `b42916af4438d791ec5c6434d4dd4ee56fc642f941a98db8249a6a0a0bb66c1d`。
源码与报告hash见`final-receipt-v1/`，产物细节见`artifact-inspect-v1/summary.json`。

原始只读报告保留，结论不照单全收：review里“无surface地址getter／TransferCopy18参”不正确，
父按SDK声明纠正为有GetData与20参；“shader已排除／唯一剩显示链路”等强断言也不采纳。
父复核还拦下初版统计1024却标576、忽略wait错误及不确定transfer资源提前释放，fresh快照单独GO后修正，未据其初稿发包。

**Scene58的交接、GPU回读及实际图像尚未在PSV验证**。新包失败时仍以新启动段、`fb f0/f1/f60`与`probe f0/f60`记录定位，
不以CPU计数或本次主机构建成功宣称功能完成。所有旧包、原始日志、源码快照与用户WIP保留。

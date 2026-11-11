# 实机启动失败与日志来源更正

**后续进展**：用户另给Scene55实机`aot.log`与模拟器`aot1.log`，已确认轻量入口进入main／GXM，
但UBC Linear初始化失败；原“romfs empty”屏是旧图片误报。Scene56改正GPU块序、映射指针及错误屏，
新采样待验，见[真实UBC故障与修正](../vita-ubc-hardware-v1/README.md)。下文保留当时调查、原始失败与来源更正。

## 用户明确的事实

1. 用户报告模拟器无问题，实体PSV打开程序出现`C1-14738-3`。
2. 用户补充原话：**“点图标后立即报错，点二次黑屏死机关机”**。
3. 用户进一步更正：**“实机没有日志，v53也是这个问题，日志是模拟器生成的”**。

所以，不能把Scene53当作实机可用基线，也不能只追查Scene54的纹理差异。
截至这条v53／v54反馈，未确认任何一版曾在这台实体PSV进入main，当时核实共有的SELF装载、导入、CRT及启动内存布局；后续Scene55新日志另见上方说明。
错误码根因尚未确定；即时失败也不能单凭时间点证明具体哪条指令出错。

已要求停止重复启动Scene54，不要求卸载、删存档、改插件或重置设备。

## 证据及边界

- `report-v1/`：第一条启动失败反馈、原`debug/aot.log`的实际字节副本及hash/mtime、主机VPK的hash。
- `provenance-correction-v1/clarification.json`：用户后续澄清的原话、日志来自模拟器、v53同样失败。
- 现有`aot.log`首行为`aot diagnostic-v53`；它不是实机启动日志。没有证据证明v53／v54在实体PSV进入`main()`。
- 主机Scene54 VPK仍为88,313,604 B、SHA-256
  `d2f0fe0cc70aa3c86678bd4b6e1f62d591ceef9e04406b1c35dbf22fdc3e4012`。
  尚未核实设备安装后的eboot字节／hash，不能把主机ZIP CRC通过当作设备安装完整性证明。
- 之前的编译、链接、SELF工具与ZIP检查rc0保持原结果，但不构成实机启动通过。

## 撤销错误的硬件验收口径

先前把`scene-native-layout-v1/accepted-v53-capture-v1/`日志及画面认可描述为“实机／on-device／hardware accepted”，
属于证据来源分类错误。正确结论只有：用户在**模拟器画面**中认可最后切换的ASSET f32＋own-vertices＋measured-only拟合。
这个配置仍是当前保留配置，但没有PSV硬件验收；原始游戏绑定数据的离线解析结论也不等于硬件启动成立。

原始日志、accepted-state.json、已有Git提交及失败记录一律保留，不改写成另一次设备运行。
当前status／graphics／accepted-binding文档添加更正；历史文本中的旧“设备”称谓应连同本说明阅读，不能再当作通过证明。

## Scene55：仅改变诊断链接，不削减场景

链接图确认：旧诊断入口既`--whole-archive`又`--no-gc-sections`；只换惰性链接仍被
`native_gxm.o → rt_fatal_trace → dispatch.o → gamelib_static.o → 游戏函数表`拉入所有生成代码。
`diagnostic-scene-link-v1`因此返回91：ld本身rc0，但后置游戏表禁止检查拒绝，失败目录v120保留。

新增显式`link --diagnostic-scene`：普通archive惰性抽取＋gc，关闭仅为完整游戏保留的force roots。
诊断入口提供ABI一致的非返回fatal处理：记录“没有guest CPU上下文”并真实`ExitProcess(1)`；不返回成功、不伪造追踪。
仅诊断编译宏开启此处理；默认完整生产模式仍用原dispatch处理，原link argv的AST等价检查通过。
完整414对象归档保留不变。该模式不是完整AOT游戏链接或游戏功能验收。

正式`diagnostic-scene-link-v2`返回0，最终仅抽取`gxm_scene.o/native_gxm.o/res_screen.o`，无game表／生成TU。
父检查主函数真实调用`gxm_scene_show`，五个场景根defined、无strong UND，entry编译零警告。

| 文件／段指标（字节，非实机峰值） | Scene54 | Scene55 |
| --- | ---: | ---: |
| eboot | 235233998 | 19859742 |
| RX PT_LOAD | 138195172 | 19612488 |
| RW PT_LOAD memsz | 3476228 | 296040 |
| SCE relocation | 55825224 | 38244 |
| VPK | 88313604 | 12534460 |

新包`build/vita-vpk/experimental-v95/MHGU-Scene55.vpk`，SHA-256
`ad11c59ee95cd245d7f9c385feb1afe7656a92a2f7445237e5c5dd99ce9150a6`。
SELF／ZIP CRC／内嵌eboot一致性／v55及模式字符串闸门通过；SFO仅TITLE/STITLE变为Probe55，ID仍MHGU00071，未改堆／权限／系统配置。
`v55-artifact-inspect-v1/summary.json`记录实际数值。完整旧场景blob在新ELF中逐字节找到，渲染C/H及生成header的hash未变，
没有通过删地图、降纹理或改绑定换体积。**C1根因尚未由设备证实；Scene55实机启动仍待用户确认。**

### 保留的检查失败与过程偏差

- `diagnostic-link-lint-v1` rc1：四项新增ISC004已修；另四项旧EXE001／PLW1510×2／BLE001未动。
  `diagnostic-lint-baseline-v2` rc0仅表示新增findings=0、括号修复AST相同、默认link argv AST未变；不是全文件Ruff clean。
- 实施子任务首次重叠edit被原子拒绝后擅自重试，并误跑一次只读Git；没有据此声称授权流程合规。
  父另存实际源码与完整会话，见`diagnostic-source-audit-v1/source-and-session.json`，后续修改均fresh快照单独GO。
- 一个只读侦察越界递归扫描项目／root，被父停止；不计作验收。两份其他侦察未消费后续用户澄清，
  报告里“v93 good”前提无效，224MiB差异阈值不能用来解释v53同样失败；保留原文而不据其发压缩／搬段探针包。
- 所有失败目录、旧VPK／ELF／完整归档／原始日志均保留。未要求用户再启动旧包、卸载、删存档或改插件。

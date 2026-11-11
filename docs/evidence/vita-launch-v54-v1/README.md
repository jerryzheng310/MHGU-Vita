# 实机启动失败与日志来源更正

## 用户明确的事实

1. 用户报告模拟器无问题，实体PSV打开程序出现`C1-14738-3`。
2. 用户补充原话：**“点图标后立即报错，点二次黑屏死机关机”**。
3. 用户进一步更正：**“实机没有日志，v53也是这个问题，日志是模拟器生成的”**。

所以，不能把Scene53当作实机可用基线，也不能只追查Scene54的纹理差异。
目前未确认任何一版曾在这台实体PSV成功启动；正在核实共有的SELF装载、导入、CRT及启动内存布局。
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

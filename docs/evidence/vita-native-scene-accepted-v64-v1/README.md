# v64 实机验收：诊断包原资源场景

## 结论

2026-11-12，用户明确“龙、地图和天空贴图都正常了”。这是 v64 诊断包在实体 PSV 上的画面确认，
不是原版游戏流程验收。

- **已接受**：v64 诊断 actor 渲染、地图渲染、天空贴图在实体 PSV 正常。
- **未接受**：原版 MHGU CG／菜单／存档／建角／村庄流程、原版 LMT 动画、原解剖 inverse-bind joints、
  全游戏所有纹理格式／材质效果、音频／影片集成。
- 正常显示的是**诊断包里的原资源场景**（m24d 五 MOD＋em071 龙），不是完整游戏原版流程。

## 证据

| 项 | 值 |
| --- | --- |
| 源日志 | `debug/aot.log`（v64），51,892 B，SHA-256 `9232bff4…` |
| 捕获 | `capture-v1/psv-aot.log`、`capture-v1/provenance.json` |
| 绘制 | `totalCalls=56 successCalls=56`；原 Draw `completedPairs=55` |
| 修复 commit | `bdc0621` |
| 包 | `build/vita-vpk/experimental-v105/MHGU-Scene64.vpk`，SHA-256 `3a712c46…` |
| 归档 | `switch-1.4-v131`，414 对象，GID `7a0d2ff5f685605a`，零警告 |
| 诊断 ELF | `diagnostic-scene-v131`，仅 3 个图形对象（`gxm_scene.o`／`native_gxm.o`／`res_screen.o`） |

关键日志行与 provenance 见 `capture-v1/provenance.json`。该目录保存的是实际 PSV 日志字节，
不是模拟器输出；原始失败与旧来源更正记录仍按 `docs/evidence/` 原样保留。

## 解释边界

- 有效修复是**组合**：每次原 Draw 各自 Reserve／写 MVP16／ReserveF／写 tint4／Draw；bones 双遍与
  gizmo 背景／每轴各自成对；不重绑 reserved ring 指针。组合已实机验证，各子改动未独立因果隔离。
- 不把 v64 通过扩大为所有 `SetDefault` API 普遍禁用、单一黑屏根因已证、LMT／原 joints 已验或全部
  纹理格式／alpha／mip 已验。
- 旧包（含 Scene54／Scene63）与旧失败记录不推荐、不改判；见[历史归档](../../archive/README.md)。

当前路线：[图形](../../graphics.md) · [纹理](../../textures.md) · [状态](../../status.md)。

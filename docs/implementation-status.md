# 实际状态

主线是复用 MHGURecomp，将 Switch MHGU 1.4.0 的 AArch32 游戏代码编译为 Vita ARMv7-A，并将 Horizon SVC／nnSDK 接到 VitaSDK。目标与任务见[要求](requirements.md)、[计划](psv-port-plan.md)。

## 当前盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp`，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`；匹配输入在 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源在 `updated/romfs/nativeNX/` |
| 生成器 | 项目维护副本 `tools/aot/`，保留上游 MIT 许可；`gen.py`、`neon.py`、`nso.py` 与基准逐字节一致，`lifter.py` 仅增加双寄存器越界检查。参考目录未改 |
| 游戏 C | main／sdk 与函数表已实际生成，当前输出 `build/mhgu-gen/switch-1.4-v4/`；生成代码不提交 |
| ARM 游戏码库 | 已实际编译归档，详情见下节；尚未链接为可运行程序 |
| 访存与系统接口 | 32 位 G2H／H2G、内存布局、静态运行时入口及 Switch API → VitaSDK 接入未完成；高基址截断不是有效映射 |
| 图形与流程 | GXM、自写 shader、CG 音视频与同步、输入、菜单及后续场景尚未接通 |
| 当前生产构建 | `src/app/vita_main.c` 经 `src/runtime/Makefile` 仍链接旧解码执行器，尚未替换 |
| 遗留手写组件 | `src/recompiled/` 未接生产，停止逐函数扩写；仅按实际接口审查可复用的 PSV SDK 叶 |
| 设备验收 | CG／菜单／选档／建角／村庄均未验收，无可运行游戏 VPK；下一正常节点是原版 CG → 可操作原版菜单，含音频 |

## 当前编译产物

- 文件：`build/vita-aot-game/switch-1.4-v3/libmhgugame.a`。
- 大小：83,075,928 字节。
- SHA-256：`8867e149befa3c912902a7e69a5d3fc1f9b1936e5a34ceabbf00758d240b67c9`。
- 384 个对象全部为 ELF32／ARMv7，VFP 寄存器参数 ABI；Clang 23 ARM 前端配合 VitaSDK sysroot／头／archiver，保留 `musttail`、`bitreverse` 与原静态断言。
- main／sdk 的地址表、函数表、数量及 `mhgugame_tables` 七项导出已定义；gamelib id 为 `9d23bedf6f96262d`。
- 扣除库内定义后仍有 67 个外部符号，包含 runtime、HLE、NEON、hook、数学及配置依赖。静态归档不等于最终链接或系统接口已实现。

## 通用发射修复

`extra_ldst` 的 LDRD／STRD 分支在 `rt == 15` 时会引用不存在的第二个寄存器。项目副本在发射访存前走现有 `Unsupported` → `rt_udf` 路径，不扩寄存器数组、不屏蔽告警、不逐函数替换。

新生成产物中有三处对应的错误收口；全量 ARM 编译日志为零告警，原两条越界告警已消失。这只解决明确的 `r16` 发射越界，不声称所有字面量池、noreturn 边界或 ARM 指令合法性均已处理。

本轮原始结果在 `evidence/static-native/engine-entry-chain-v1/aot-lifter-port-generate-v1/`、`aot-lifter-port-arm-archive-v1/` 与 `aot-lifter-port-arm-artifacts-v1/artifact-report.json`。旧产物和原始告警保留，不改判。

资源根保持 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`；程序 VPK 与资源分开。开发侧只审查代码与 Vita 编译产物，不做 PC／Android 游戏对照或功能夹具；功能由用户上机确认。环境与构建命令见[环境](vita-environment.md)。

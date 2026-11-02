# MHGU-Vita 文档入口

**路线：逆向原版引擎函数、数据和控制流，静态还原／转换为代码，由VitaSDK编译成PSV原生程序。** 不使用JIT，也不以逐指令3DS解释器作为最终生产方案。

第一版仍是原版CG → 菜单 → 选档 → 创建角色 → 进入村庄，包含CG音画同步、菜单／村庄BGM和必要音效。资源 `ux0:/data/mhxx/data`，程序VPK／纯资源ZIP分开；图形走PSV GPU／原生GXM，不以软件渲染或伪菜单替代。

## 当前口径

**没有可玩的第一版或菜单候选。** 现有Vita构建仍链接A32解释后端，原生替换尚未完成；旧后端仅保留作历史／宿主对照，不再继续补指令／服务停点，待补349读取观察器组暂停。

首个[SDK原生C切片](../src/recompiled/README.md)已完成有界内部验证：187项受控宿主检查零失败，VitaSDK ARM对象／可重定位链接及隔离门通过，无旧解释器依赖。生产平台绑定与游戏入口尚未接通；下一步核实外层调用链并接真实原生实现，平台胶水不算引擎玩法已恢复。下一正常用户实机节点仍是原版CG→可操作菜单，含同步、BGM／音效和GXM，不逐bug发停点包。

| 文档 | 用途 |
| --- | --- |
| [目标与硬性要求](requirements.md) | 静态原生路线、原版流程与验收边界 |
| [当前实施计划](psv-port-plan.md) | 原函数恢复、原生链接及资源／GXM／音频主线 |
| [实际状态](implementation-status.md) | 历史后端证据、未验收候选与原生未实现部分 |
| [本机环境与资源布局](vita-environment.md) | 已核实SDK、离线工具链、调用环境和旧加载器输入 |
| [重大变动记录](changes.md) | 033路线决定、034原生切片与不可改写的历史 |
| [AGENTS.md](../AGENTS.md) | 编排、正式验证、实际副本、提交及模型规则 |

## 证据分类

- 旧用户实机日志只绑定source927ff…与`0x12AAE4`底座，不是游戏画面／音频。
- 服务解释后端候选曾有5407项宿主检查、0失败；后补全量覆盖代码仅C11语法通过，整项未验收／未提交，E观察组未实现即暂停。不是原镜像、静态引擎或新设备运行。
- 旧map基线见[历史接受](evidence/runtime/srv-bootstrap-c-v1/map-accepted-result-v1.md)，其ARM结果只绑定当时源码，不能外推到未验收工作树。
- 历史资源复制、包和日志说明见[旧底座指南](vita-smoke-test.md)，本次不请求重新安装测试包或重打资源。

## 按实际实现需要查阅

- [原始3DS输入事实](mhxx-3ds-pack-analysis.md)
- [3DS与资源约束](mhxx-3ds-vita-feasibility.md)
- [资源格式](formats/arc-tex-mod-mrl-lmt.md) · [CRO](formats/cro.md)
- [单屏与原版输入要求](psv-interaction-spec.md)
- [既有兼容模型资料](compatibility/README.md)

不再以扩大宿主服务覆盖、报告或探针数量作为主线。只参考指定VitaSDK与biko3-vita调用环境，toolchains仅离线；shader本项目重写，不复制参考工程或扩外部模拟器研究。

## 历史与工作纪律

旧Switch／第三方recomp路线页已从活动docs移除，实际原件在备份；这不等于禁止用户此次明确要求的**本项目原版引擎静态原生还原**。不重新引入这些旧页或第三方路线，历史[审计](reference-audit.md)只作追溯。证据、原始资源、用户debug、旧包与失败不删除、不追改。

复杂编程交DeepSeek；简单局部任务交Qwen3.8 Flash且每次显式`:xhigh`；27B停派。每项完整验收后独立commit，未验收代码不夹带。部分资料本地／被忽略，干净克隆不一定齐全，不改忽略规则掩盖。

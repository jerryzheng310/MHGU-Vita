# MHGU-Vita 项目工作规则

本文件只记**当前有效**规则；用户最新决定优先。历史事实、原始失败与证据不改写，入口见 [docs/changes.md](docs/changes.md)。

## 1. 主线与代码基准

- **移植基准是 `references/MHGURecomp`（只读）**：Nintendo Switch MHGU 1.4.0 的 32 位 ARM 代码静态重编译为 C —— AOT 生成器、宿主 runtime、`plat_*` OS 抽象与图形／输入等后端。本项目复用其生成管线与原函数，**复用优先，不重复手写基准已提供的原函数**；基准地图与保留评估见 [docs/mhgu-recomp-reuse.md](docs/mhgu-recomp-reuse.md)。
- 判断“是不是解释器”看实际执行路径，不看外形：寄存器结构体、guest 地址访问、静态函数表都不构成解释器证据。生产仍禁止 JIT、运行时取指／解码、逐指令 PC 分派；旧 A32 后端只作历史／宿主对照，不再是产品主线。
- 基准中可选的 `runtime/interp.c`（运行期改动代码／cheats、Forge 用）在 **Vita 生产必须不链接／关闭**；这是配置要求，不是否决基准 AOT 路线的理由。
- 交付目标不变：**原版 CG → 原版菜单 → 选档 → 建角 → 进村**，含 CG 音画同步、菜单／村庄 BGM 与必要音效；图形由 PSV GPU／原生 GXM 承担，shader 本项目重写，不用 CPU 软件渲染或自制菜单冒充。
- 资源根 `ux0:/data/mhxx/data`，日志／状态在父目录 `ux0:data/mhxx`；程序 VPK 与纯资源 ZIP 分开交付，用户原始资源不进 VPK。路径与打包边界本轮不改。
- 本次采用**代码基准**：不擅自更换或删除用户现有的 3DS MHXX 游戏输入，不宣称 Switch 与 3DS 资源可互换；需要匹配输入时由用户确认／提供。

## 2. 分工与验收

- 父会话只做**代码审查＋必要的编译／产物检查**；**功能验收由用户在实体 PSV 上确认**。不扩测试、不为充分证明堆夹具或写长报告另开工程。
- 下一正常实机节点：**原版 CG → 可操作原版菜单（含音效）**。不按单个 bug 或函数停点反复发包请用户测。
- 每个任务明确唯一目标、绝对路径、可写范围与回传证据；子代理不再嵌套派发。同一目录只允许一个写者。
- 编辑已有文件前先保存当前磁盘实际字节／SHA-256／mtime（不拿 Git 内容或改过的 `.pre` 冒充）；**再次修改需要 fresh 实际副本与事前 GO**；工具 partial 失败不自动重试、不回滚、不重构中间盘面。
- 正式命令由父会话经 `tools/mhxx/evidence_run.py` 执行：不设超时、不自动重试、不复用或清理失败输出，失败即停，修复与新运行另行授权。
- Git 只由父会话执行：按精确范围、作者 `JerryZheng <501950452@qq.com>`、每项验收后独立 commit；不 `git add .`、不夹带未验收代码、不擅自 push／amend／rebase。
- 子任务由 Qwen3.8 Flash 承担，按现有 agent 配置显式使用 `xhigh` 档位；不写临时模型路由或过时的 provider 硬 ID，不修改全局模型／服务配置，不派其他模型。

## 3. 保留与环境边界

- 不删除：用户原始游戏输入／资源、`references/`（含 `references/repacks/3ds_pack`）、用户 `debug/`、历史 evidence 与失败记录、旧构建包、现存 26 条 WIP 源码、暂停且未验收的 `src/platform/vita/native_arbiter.[ch]`。删除活动条目不等于删除历史证据。
- 调用环境仍只参考本机 VitaSDK 与 `/root/test/WineVita/biko3-vita`；`/root/test/WineVita/toolchains` 仅作离线 shader 构建工具、不进 VPK；不复制 biko3 的 `.cg`、GXP、内嵌程序数组或游戏逻辑。
- 文档只写已核实事实、用户明确决定与真实状态。没有各自独立证据时，不写“功能已验收”“源码等价已证明”“SDK 最终链接成功”。原始失败与违规不因后续通过而改名或改判。
- 源码大小：64KB 只是审查提示，不是硬限制；超阈值核实职责即可，不因此删注释或机械拆分。

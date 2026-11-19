# MHGU-Vita 项目工作规则

本文件只记**当前有效**规则；用户最新决定优先。历史事实、原始失败与证据不改写，入口见 Git 与 [docs/decisions.md](docs/decisions.md)。

## 1. 主线与代码基准

- **代码基准是 `references/MHGURecomp`（只读，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）**：Switch MHGU 1.4.0 的 32 位 ARM（AArch32）代码静态重编译为 C —— AOT 生成器、宿主 runtime、`plat_*` OS 抽象与图形／输入等后端。本项目直接复用其生成器、runtime 与代码，**复用优先，不重复手写基准已提供的原函数**；目标处理器是 VitaSDK 的 ARMv7-A／Cortex-A9。基准地图与保留评估见 [docs/mhgu-recomp-reuse.md](docs/mhgu-recomp-reuse.md)。
- **当前实机节点（v64）**：诊断包在实体 PSV 已显示原龙／地图／天空贴图（用户确认），日志 56 Draw 全成功、55 个原 Draw uniform pair；这是诊断包里的原资源场景，不是游戏启动或原版流程验收。逐 Draw uniform 生命周期、纹理与骨线边界见 [图形路线](docs/graphics.md)、[纹理路线](docs/textures.md)、[v64 验收证据](docs/evidence/vita-native-scene-accepted-v64-v1/README.md)。下一正常节点仍是原版 CG → 可操作原版菜单（含音效），不按单个 bug 发 probe 包。
- **独立 CG 后端已实机验收（v16）**：用户确认实际 movie05 音画播放符合预期，1535 帧完整呈现、2403 音频块完成排空；四槽真实帧队列按显示序出队。关键问题／复用约束见 [CG 播放技术基线](docs/native-movie-playback.md)。这是独立原片播放验收，不等于游戏开场 CG→菜单已接通；CG 专项探针到此结束，下一步回主线 movie::Decoder 视频接口与原版菜单。
- **系统 API 只按 Switch 侧移植**：Horizon SVC、nnSDK 以及基准 runtime kernel／HLE／services 的既有实现对接 VitaSDK；图形不做 NVN 翻译——NVN 入口只作场景提取，渲染用原生 GXM 自建，shader 本项目自写并离线编 GXP，纹理离线转 GXM 可采样格式（[docs/textures.md](docs/textures.md)）；文件、线程、同步、时间、输入、音频按 Switch 接口语义接真实 Vita 能力，保留 Switch 调用约定与对游戏可见的协议语义，句柄映射到实际 Vita 对象，不把客户机编号直接当作 Vita 内核值。接缝索引见 [Switch API 适配](docs/compatibility/README.md)。
- **匹配的输入已经找到**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main 完整 BuildID `fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000`，元数据 `references/repacks/switch_pack/modules.json`），资源在 `references/repacks/switch_pack/updated/romfs/nativeNX/`。所有用户原件保留，不主动改或删。
- 判断“是不是解释器”看实际执行路径，不看外形：寄存器上下文、guest 地址访问、静态函数表属 AOT ABI，不构成解释器证据。生产禁止 JIT、运行时取指／解码、逐指令 PC 分派；基准里可选的 `runtime/interp.c` 回退在 **Vita 生产必须不链接／关闭**。现存的旧解码执行后端只是待替换产物，不再是产品主线。
- 交付目标不变：**原版 CG → 原版菜单 → 选档 → 建角 → 进村**，含 CG 音画同步、菜单／村庄 BGM 与必要音效、原版 UI 与真实 GPU。图形由 PSV GPU／原生 GXM 承担，shader 本项目重写，不用 CPU 软件渲染或自制菜单冒充；以 Switch 原版单屏 UI 为基准，不自造 UI。
- **资源只走离线转换→端上直接文件读取**（用户最新决定）：原版 romfs 只作开发机脚本输入，脚本解包／转换并生成运行时索引；PSV 不读取或挂载原版 RomFS，也不构造虚拟 RomFS 镜像。不可用“镜像表在RAM、payload是松散文件”绕回 RomFS storage 路线。端上读取转换后的文件，Switch 调用协议由适配接缝保持；未知资源格式明确报未支持，不假转换／假成功。
- 资源根 `ux0:/data/mhxx/data`，日志／状态在父目录 `ux0:data/mhxx`（只是目录名，不表示任何外部系统依赖）；程序 VPK 与转换资源 ZIP 分开交付，用户原始资源不进 VPK，也不要求 PSV 自行解包转换。路径与打包边界不改。

## 2. 分工与验收

- 父会话只做**代码审查＋Vita 交叉编译与产物检查**；**功能验收由用户在实体 PSV 上确认**。不扩测试、不为充分证明堆夹具或写长报告另开工程。基准的 PC／Android 路线已有社区验证，本项目不做其重编译、运行对照或功能夹具；主机上运行基准原 `gen.py` 只是构建步骤，不算功能验收。
- 下一正常实机节点：**原版 CG → 可操作原版菜单（含音效）**。不按单个 bug 或函数停点反复发包请用户测。
- 每个任务明确唯一目标、绝对路径、可写范围与回传证据；子代理不再嵌套派发。同一目录只允许一个写者。
- 编辑已有文件前先保存当前磁盘实际字节／SHA-256／mtime（不拿 Git 内容或改过的 `.pre` 冒充）；**再次修改需要 fresh 实际副本与事前 GO**；工具 partial 失败不自动重试、不回滚、不重构中间盘面。
- **运行日志每次启动清旧**：任何新增或维护中的程序运行日志，都必须在本进程首次文件写入前删除旧日志并新建；同一次运行只初始化一次，不能每行／reopen 时再次删除。并发初始化或新建失败不得追加旧文件，可退为 console-only；需要保留上轮日志时先在宿主人工复制。宿主构建 evidence 仍按独立运行目录记录，不套用此自动删除规则。
- 正式命令由父会话经 `tools/mhxx/evidence_run.py` 执行：不设超时、不自动重试、不复用或清理失败输出，失败即停，修复与新运行另行授权。
- Git 只由父会话执行：按精确范围、作者 `JerryZheng <501950452@qq.com>`、每项验收后独立 commit；不 `git add .`、不夹带未验收代码、不擅自 push／amend／rebase。
- 子任务模型服从最新用户授权和本机有效模型配置；不写临时模型路由或过时的 provider 硬 ID，不修改全局模型／服务配置，不派其他模型。

## 3. 保留与环境边界

- 不删除：用户原始游戏输入与资源、`references/`、用户 `debug/`、现存 WIP 源码、暂停且未验收的 `src/platform/vita/native_arbiter.[ch]`。历史 evidence／失败记录／旧包默认保留，**本轮例外**是用户已明确授权：关键 CG 技术与最小验收依据提交后，父会话按精确清单删除本轮过期 AVC 包、中间产物、审查日志及被替代的逐版交付说明；保留当前可用 CG 包／资源、v16 最小实机依据和 Scene64。只删除工作树条目，不改判历史、不改写 Git 历史，也不自动清理后续新失败。
- **构建必要依赖可由开发侧自行安装**（用户已许可）：只装当前构建实际需要的包，**优先项目局部环境**（例：生成器所需 `lz4` 装在 `build/vita-aot-deps/python-v1`），不装进 VPK，不改全局 SDK／模型／服务配置，也不顺手安装其他用途的依赖或做 PC／Android 编译对照。
- **工具与转换器必须固化在可提交位置，`build/` 只放可丢弃产物**（用户 2026-11-19 决定）：任何转换器、生成器、逆向／解析脚本、校验器、打包脚本、shader 源及其编译产物头，都必须放在 Git 正常跟踪的目录（`tools/`、`src/`），**不得放在 `build/`**；也不得用 `git add -f` 把工具塞进被 ignore 的 `build/` 来冒充固化。`build/` 是随时可整体删除的输出区，只允许放可再生的中间产物与产物包。判据是**可复现性**：删掉整个 `build/` 后，仅凭 Git 跟踪内容 ＋ `references/` 原始输入 ＋ 文档记录的规则，必须能重建全部交付物；做不到即违规。逆向得出的格式规则同时写进 `docs/formats/`，让脚本与规则互为备份。已发生的教训：`gui2json.py` 只存在于 `build/gui-layout-v1/`，随 `build/` 删除而丢失，只能照 §10／§11 文档重写；`make_pack.py` 靠 `git add -f` 才幸存。**「放进 `tools/`」不等于固化**：本仓库 `.gitignore` 有 `tools/*`，只有显式 `!` 例外的子目录才正常跟踪，所以新建工具后必须用 `git check-ignore --no-index <路径>` 验证它**不**被忽略（已跟踪文件不会被报告，必须加 `--no-index` 才能测出新文件的真实待遇）；被忽略就补 `.gitignore` 例外，而不是用 `-f` 强塞。`tools/vita/` 原先就在忽略区内，本轮已补 `*.py`／`*.sh` 例外。
- 调用环境仍只参考本机 VitaSDK 与 `/root/test/WineVita/biko3-vita`；`/root/test/WineVita/toolchains` 仅作离线 shader 构建工具、不进 VPK；不复制 biko3 的 `.cg`、GXP、内嵌程序数组或游戏逻辑。
- 文档只写已核实事实、用户明确决定与真实状态。没有各自独立证据时，不写“功能已验收”“源码等价已证明”“SDK 最终链接成功”。原始失败与违规不因后续通过而改名或改判。
- 旧版 graphics／textures／status 正文已原样归档在 `docs/archive/`，只作历史，不是当前操作指南；活动页只留当前事实与索引。
- 源码大小：64KB 只是审查提示，不是硬限制；超阈值核实职责即可，不因此删注释或机械拆分。

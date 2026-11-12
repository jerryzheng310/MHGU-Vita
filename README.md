# MHGU-Vita — 基于静态重编译的 PS Vita 移植

把 Switch MHGU 1.4.0 的 32 位 ARM（AArch32）代码按 AOT 静态重编译搬到 PS Vita，跑原版内容：
**原版 CG → 原版菜单 → 选档 → 建角 → 进村**，含音画同步与 Switch 原版单屏 UI。

- **代码基准**：只读的 `references/MHGURecomp`（审阅版本 `c25f1c88…`）。
  复用其生成器、runtime 与游戏代码，本项目只补 Vita 侧适配，目标处理器是 ARMv7-A／Cortex-A9。
- **输入**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main BuildID
  `fb08f1d2…`）＋ `references/repacks/switch_pack/updated/romfs/nativeNX/`。用户原件保留不动。
  **原版 romfs 只作开发机离线脚本输入**；PSV 不读取、不挂载、也不构造虚拟 RomFS 镜像，端上只直接
  读转换后的文件。
- **系统接口**：Horizon SVC／nnSDK 按 Switch 语义接 VitaSDK。Switch 调用协议保留，由 nnSDK／资源
  加载 HLE 适配直接文件，不恢复 fsp storage。**图形不做 NVN 翻译**：NVN 入口只作场景提取，渲染用
  原生 GXM 自建，shader 自写并离线编 GXP；纹理离线转 GXM 可采样格式。
- **离线转换**：`tools/mhxx/vita_assets.py` 从已解包 romfs 目录生成端上直接读取的转换文件。当前只
  完成纹理首阶段（BC1／BC3 level 0 → GXM swizzled）；m24d v2 实测 68 identity、43 转换、
  25 out_of_scope、0 failed，native 16,103,936 B、ZIP 16,148,981 B／45 entries；`gameComplete`
  恒 false，runtime native loader 仍 pending。CG／BGM／GUI／LMT 与完整 game loader 未完成。
- **现状**：v64 诊断包在实体 PSV 显示原资源场景：龙、地图和天空贴图正常（用户确认），日志
  56 Draw 成功、55 个原 Draw pair；这是诊断场景，不是游戏启动。正式最后归档 `switch-1.4-v131`
  （414 对象，零警告）；当前源码后续 boot 监管候选未 SDK 验证，archive132 仅 started、无结果，
  不能称 SDK 构建或链接成功／失败。设备验收仍 0/5 场景（CG／菜单／选档／建角／村庄）。
- **仍缺／下一队列**：补齐离线各类型 converter → 定位真实 ARC／TEX 资源入口与直接文件 HLE →
  接原版 boot／CG／声音／菜单。下一正常实机节点仍是完整原版 CG → 可操作原版菜单（含音效），
  不发只阶段日志包。
- **边界**：生产与诊断链接分开，轻量诊断 link 不塞游戏表；程序 VPK 与纯资源 ZIP 分开，
  资源根 `ux0:/data/mhxx/data`；不替换官方菜单、不软件渲染、不重写基准原函数。旧解码／3DS WIP
  保留，但不在活动推荐。

索引：[文档入口](docs/README.md) · [要求](docs/requirements.md) · [计划](docs/plan.md) ·
[实际状态](docs/status.md) · [当前决定](docs/decisions.md) · [离线资源](docs/offline-assets.md) ·
[图形](docs/graphics.md) · [纹理](docs/textures.md) · [内存](docs/memory.md) ·
[基准复用](docs/mhgu-recomp-reuse.md) · [模块映射](docs/engine-layer-map.md) ·
[Switch API 适配](docs/compatibility/README.md) · [本机环境](docs/vita-environment.md) ·
[v64 验收证据](docs/evidence/vita-native-scene-accepted-v64-v1/README.md) ·
[离线转换证据](docs/evidence/vita-offline-assets-v1/README.md) · [历史归档](docs/archive/README.md) ·
[AGENTS](AGENTS.md)

功能验收由用户上机确认；不做基准 PC／Android 路线的重编译或运行对照。原始资源、`references/`、
用户 `debug/`、历史证据与旧包不删不改。

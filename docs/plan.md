# 当前计划

唯一有效队列。事实盘面见[实际状态](status.md)，目标见[要求](requirements.md)，纹理细节见[纹理路线](textures.md)。

## 队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **纹理路线收口**：装机跑 `build/vita-vpk/experimental-v72/MHGU-UBC3Probe72.vpk`（stamp `diagnostic-v35`，怪物 + 地图 + 深度），读 `ux0:/data/mhxx/aot.log` | 屏上认出怪物与地图、日志 `init linear rc=0` ⇒ UBC3 直通成立；分支见[纹理路线](textures.md) §7 |
| 2 | **恢复游戏入口**：`aot_main.c` 从纹理探针切回一次真实 `rt_boot_start`，按 `stage`／`main_started`／`owner_held`／`main_finished` 等待与释放 | 设备上出现真实阶段日志（启动库、Loader、`nn::init::Start`），失败点带真实 rc |
| 3 | **补服务缺口**：appletOE／AM 剩余命令、raw `hid` IPC 与共享 ring、audio、VI | 游戏启动链上不再因未实现服务 FATAL；日志逐项可定位 |
| 4 | **图形 M2**：NVN 入口场景提取 → GXM 前向渲染，角色可操作、持武器、场上有怪 | 用户实机确认：能移动／攻击、贴图不错乱、无持续崩溃 |
| 5 | **CG 音画（M3）**：影片解码、按时间戳调度、音频不随渲染帧率变化 | 用户实机确认：原版 CG 出声出画、可继续／跳过、不残留旧帧旧音 |
| 6 | **原版菜单（下一正常节点）**：标题与菜单可操作，含 BGM 与按键音效 | 用户实机确认：Switch 原版单屏 UI，按键可导航／确认／返回 |
| 7 | 后续：选档 → 建角 → 进村 | 逐项以真实画面、声音与操作验收 |

## 生产入口替换

当前根 `Makefile` 的 `vita-runtime` 仍编旧解码后端（`src/runtime/Makefile` → `src/app/vita_main.c`）；
AOT 线是独立的 `src/platform/vita/aot_main.c` ＋ `tools/vita/gen_game.py link`。替换以实际构建配置与产物
符号为准，不以文档声明代替。

## 边界

- 复用优先：基准已有的原函数不重复手写；`references/` 始终只读。
- 只做当前功能必要的编译／链接／最小核验；不新建测试基座、不扩报告工程、不做基准 PC／Android 对照。
- 资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`、程序 VPK 与纯资源 ZIP 分开。

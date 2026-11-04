# 实际状态（事实表）

目标见[要求](requirements.md)，任务队列见[计划](psv-port-plan.md)，基准地图见[基准复用](mhgu-recomp-reuse.md)。历史检查数、VA 清单、逐轮失败与代理会话记录不在本页重复，入口见[变动记录](changes.md)与 `evidence/`。

## 1. 盘面

| 项 | 真实状态 |
| --- | --- |
| 基准代码 | `references/MHGURecomp` 存在且只读，本项目按其 AOT 路线移植；审阅版本见[基准复用](mhgu-recomp-reuse.md) |
| 生成的游戏 C | **本地没有。** 基准仓库不提交游戏文件与生成 C，当前也没有 `generated/` 目录；不能称已有一整套可编的本地生成游戏函数 |
| Vita 生产入口 | **仍是旧解码器**：根 `Makefile` `vita-runtime` → `tools/vita/build_runtime.py` → `src/runtime/Makefile`（编 `backend_entry*`、`runtime_run*`），入口 `src/app/vita_main.c`，仍按 PC 解码执行原指令流 |
| `src/recompiled/` 手写模块 | **未接生产**：只被 `tests/recompiled/Makefile` 引用；`native_arbiter`／`native_mutex` 在 `src/runtime/Makefile` 与 `tools/vita/*.py` 零命中。用途与保留分类见[组件说明](../src/recompiled/README.md) |
| `native_arbiter.[ch]` | 原稿未验收、暂停：两轮真实 ARM pthread 头错误仍未闭合（是真实编译错误，不是只有 LSP 提示）。不写“SDK 最终链接成功／全编译成功／功能已验证” |
| 平台层／GXM／音频／输入／文件 | Vita 侧 `plat_*` 与 GXM 桥、CG 音视频、真实输入、原生文件与线程适配尚未接 |
| 五场景（CG／菜单／选档／建角／村庄） | **均未设备验收**；没有可玩第一版，也没有菜单候选 |
| 下一节点 | 原版 CG → 可操作原版菜单（含音效），由用户实机确认 |

## 2. 旧切片结果如何解读

`src/recompiled/` 与各宿主／ARM 切片（svc_platform、application(+hooks)、startup_registry、type_registry、boot_driver、boot_context、boot_job、job_worker、worker_sync、worker_dispatch）各自的 host／ARM 结果，只是**当时那份源码与产物的记录**：受控宿主夹具、可重定位 REL 与符号检查。它们不是游戏实现，也不是当前主进度；不并入“引擎已移植”。原始失败、部分应用状态与流程偏差原样保留在 `evidence/`。

与基准的逐函数等价性**未审**：现有手写模块哪些与基准生成函数重复、哪些可作平台适配、哪些该停，只是模块级分类（见[基准复用](mhgu-recomp-reuse.md)），未逐个函数判定，不能写成“已判全重复／全部保留／全部删除”。

## 3. 基准侧已核对的事实

见 [MHGURecomp 基准复用](mhgu-recomp-reuse.md)：Switch MHGU 1.4.0／`NX-NXFP2-a32`／NintendoSDK 4.4.2；`make gen` 经 `tools/gen.py` 产 C；`runtime/main.c` 启动序；游戏码以动态库加载；`cpu.h`／`rt.h` 属 AOT 执行约定而非运行时解码；可选 `interp.c` 在 Vita 生产须关闭；平台接缝是 `platform.h` 的 `plat_*`；真实依赖 SDL3／Vulkan／shaderc／VMA／FFmpeg／pthread。subsdk0 影片在基准里也**不是重编译产物**，而走宿主 FFmpeg。

## 4. 交付与环境

资源根 `ux0:/data/mhxx/data`，日志父目录 `ux0:data/mhxx`，程序 VPK 与纯资源 ZIP 分开。历史已测底座包与用户回传日志绑定其当时源码，不绑定当前工作树，也不代表场景验收。本机 SDK／工具链事实见[环境](vita-environment.md)。

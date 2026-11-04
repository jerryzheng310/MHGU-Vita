# `src/recompiled/` — 遗留手写组件（保留待审，未接生产）

本目录是在采用 `references/MHGURecomp` 基准**之前**，按固定原镜像逐函数手工静态还原的组件。当前状态：

- **未接任何生产构建**：只被 `tests/recompiled/Makefile` 引用；`src/runtime/Makefile` 与 `tools/vita/*.py` 里没有本目录源，Vita 生产入口仍是 `src/app/vita_main.c` ＋ 旧解码器。
- **代码保留不删除**，历史原始证据、失败与部分应用状态也不删。
- **后续优先复用基准生成／已有的原函数**，不再按原节奏继续手写下一片。分类与理由见 [MHGURecomp 基准复用](../../docs/mhgu-recomp-reuse.md)，真实盘面见 [实际状态](../../docs/implementation-status.md)。

## 组件一览（用途／状态）

| 组件 | 当时的用途 | 当前分类 |
| --- | --- | --- |
| `svc_platform.[ch]` | 3DS ConnectToPort／服务注册薄封装及 Vita 绑定 | 核对基准服务 ABI 后再决定复用 |
| `application.[ch]`＋内部头 | 应用启动／生命周期入口与 helper | 需接口／ABI 核对 |
| `application_hooks.[ch]`、`startup_registry.[ch]` | 回调槽／模式选择／名称锁存／原子标志；侵入式启动登记链 | 与基准职责可能重叠，暂停再造待核（名称相近不等于等价） |
| `type_registry.[ch]`、`boot_driver.[ch]`、`boot_context.[ch]`、`boot_job.[ch]` | 类／类型描述符登记与排序、启动驱动、启动上下文、Job 基础 | 与基准生成函数职责可能重叠，暂停再造待核 |
| `job_worker.[ch]`、`worker_sync.[ch]`、`worker_dispatch.[ch]` | worker 状态／栈、gate 与事件同步、任务派发 | 与基准线程／派发能力可能重叠，暂停再造待核 |
| `../platform/vita/native_mutex.[ch]` | 真实 `SceLwMutex` 后端 | 平台适配候选 |
| `../platform/vita/native_arbiter.[ch]` | 等待／唤醒仲裁后端 | 未验收、暂停（两轮真实 ARM pthread 头错误未闭合） |

## 证据边界

各组件的宿主检查数、ARM 对象／REL 与符号结论只绑定**当时那份源码与产物**，是受控夹具／可重定位产物，不是游戏实现、不是最终 ELF、也不是设备验收；逐轮原始输出留在 `docs/evidence/static-native/`，本页不再复制门禁流水账。类名、函数名与模块归属均为恢复时的描述性命名，不是原版正式符号；与基准的逐函数语义等价性**未审**。

# `src/recompiled/` — 遗留手写组件（保留，停止扩写，不在 Switch 主线）

本目录是**采用 `references/MHGURecomp` 基准之前**，按固定原镜像逐函数手工静态还原的组件。

- **未接任何生产构建**：只被 `tests/recompiled/Makefile` 引用；`src/runtime/Makefile` 与 `tools/vita/*.py` 里没有本目录源，Vita 生产入口仍是 `src/app/vita_main.c` ＋ 旧解码执行器。
- **不再沿旧函数链扩展**：新主线直接复用基准生成的原函数。这里只保留代码以避免损失，不再排“接入候选”任务，也不按原节奏手写下一片。
- 历史原始证据、失败与部分应用状态同样不删。分类与理由见 [MHGURecomp 基准复用](../../docs/mhgu-recomp-reuse.md)，真实盘面见 [实际状态](../../docs/implementation-status.md)。

## 组件

启动与上下文（`boot_context`、`boot_driver`、`boot_job`、`startup_registry`）、应用与回调（`application`、`application_hooks`）、类型登记（`type_registry`）、worker 与同步派发（`job_worker`、`worker_sync`、`worker_dispatch`）、旧系统薄封装（`svc_platform`，不纳入 Switch 系统接口实现）。名称都是恢复时的描述性命名，不是原版正式符号。

同类的真实 PSV SDK 叶在 `../platform/vita/`：`vita_io.[ch]`、`native_mutex.[ch]` 可按新接口复用，但不直接搬原有语义；`native_arbiter.[ch]` 未验收、暂停。

## 证据边界

各组件的主机检查数、ARM 对象／REL 与符号结论只绑定**当时那份源码与产物**，是受控夹具／可重定位产物，不是游戏实现、不是最终 ELF、也不是设备验收；逐轮原始输出留在 `docs/evidence/static-native/`，本页不复制门禁流水账。与基准的逐函数语义等价性**未审**。

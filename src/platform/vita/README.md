# `src/platform/vita/` — Vita 原生接口

本目录只放 Vita 原生接口，不承载独立探针、伪菜单或整份运行时源码。目标见[要求](../../../docs/requirements.md)，真实盘面见[实际状态](../../../docs/implementation-status.md)。

## 现有内容

- `vita_io.[ch]`：真实 Vita 文件 I/O 叶。**已接生产**（`src/runtime/Makefile` 取 `src/platform/vita/vita_io.c`）。
- `native_mutex.[ch]`：真实 `SceLwMutex` 叶，**未接生产**；可按新接口复用，但不直接搬原有语义。
- `native_arbiter.[ch]`：等待／唤醒叶，**未验收、暂停**。

程序入口在 `src/app/vita_main.c`（**当前生产入口，仍按 PC 解码执行原指令流**）；执行／内存在 `src/runtime/`；宿主回归在 `tests/runtime/`，不进 VPK。历史源码与产物保留，不作为当前移植进度。

## 新平台落点

基准 `references/MHGURecomp` 在 `runtime/platform.h` 提供 OS 抽象 `plat_*`（reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler），实现只有 `platform/{windows,linux}.c`。本目录是补 **Vita 实现体**的落点；同时把 GXM、真实音频、输入、线程与文件接在同一层边界上，不让平台代码混进生成函数的逻辑。`plat_*` 只是 OS 抽象，不是唯一后端：系统接口角色索引见 [Switch API 适配](../../../docs/compatibility/README.md)，保留分类见 [基准复用](../../../docs/mhgu-recomp-reuse.md)。

## 边界

图形按 Switch NVN 后端语义走原生 GXM、shader 本项目重写（不复制 biko3 的 `.cg`／GXP／数组）；音频与五场景尚未接通，不把 GPU 调用环境当成音频完成。资源入口 `ux0:/data/mhxx/data`，日志父目录不变，VPK 不含游戏资源。**目录职责整理不是移植完成的声明。**

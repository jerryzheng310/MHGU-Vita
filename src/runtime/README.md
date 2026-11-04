# `src/runtime/` — 历史逐指令执行后端（非主线）

本目录是**旧路线的执行／内存／调度实现**：`backend_entry*`（受限 ARM 执行、指令／路径边界、栈传送）、`guest_map*`（客体地址空间、权限、已知性）、`runtime_run*`（持久会话与结果报告）、`state_json.[ch]`（Vita／宿主共用生产 JSON）。它仍是**当前 Vita 构建实际链接的后端**：根 `Makefile` `vita-runtime` → `tools/vita/build_runtime.py` → 本目录 `Makefile`，入口 `src/app/vita_main.c`。

**主线不是这里。** 当前移植基准是 `references/MHGURecomp` 的 AOT 静态重编译（见 [MHGURecomp 基准复用](../../docs/mhgu-recomp-reuse.md)、[模块映射](../../docs/engine-layer-map.md)）。本目录的逐指令解码／PC 分派属历史／宿主对照，不再作为产品主线扩展；替换完成后须以构建配置与产物符号证明未再链接它。

程序入口在 `src/app/`；3DS 用户态 HLE 桥在 `src/compat/3ds/`；Vita I/O 在 `src/platform/vita/`；宿主回归在 `tests/runtime/`，不进 VPK。

## 模型仍可复用，不必重新扩 CPU

后端里的服务对象／内存权限／knownness／epoch／生命周期等模型，是**按 ABI 与实际依赖审查后可挑选复用的资产**——复用它们不等于重新去补指令或扩 CPU 后端。复用前提：脱离逐指令执行路径、按真实依赖核实，不包一层原生壳仍由解释器执行。历史检查数与逐轮失败留在 `docs/evidence/`，各绑定当时源码，不在本页复述，也不当作当前进度。

## 环境

本机 SDK 与项目局部 newlib 头覆盖保持不动，见[已核实环境](../../docs/vita-environment.md)；不重装 SDK、不把宿主 glibc 头带进 ARM 构建。资源入口 `ux0:/data/mhxx/data`、日志父目录、VPK 只含程序的边界不变。**这个受限启动后端不代替交付。**

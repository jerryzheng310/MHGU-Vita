# PSV 平台接口

本目录只承载 Vita 原生接口，不再作为独立探针、伪菜单或全部运行时源码的容器。项目要求见[目标](../../../docs/requirements.md)，真实进展见[实施现状](../../../docs/implementation-status.md)。

## 当前目录职责

- `vita_io.[ch]`：Vita 文件 I/O 适配。
- 程序入口已搬到 `src/app/vita_main.c`。
- 原版执行、内存和调度已搬到 `src/runtime/`。
- 用户态 3DS 服务桥已搬到 `src/compat/3ds/`。
- 原主机回归源已搬到 `tests/runtime/`，不打入 VPK。

这是源码职责整理，不是已完成游戏移植的声明。搬迁时 37 份文件逐字节保持一致，旧独立验证／UI 原型共 25 份活动文件已删除；历史二进制／构建产物原地保留，不再作为开发目标。

## 图形、音频与资源边界

- 图形走原生 GXM，GPU 处理图形管线，不以 CPU 软件渲染替代。
- 调用环境只参考本机 SDK 与指定 biko3-vita 工程；本项目自行编写 shader，不复制其源码／GXP／数组。用户允许项目外工具链仅用于离线编译，不进入 VPK。
- 第一版需要原版 CG 音画同步、菜单／村庄 BGM 和必要音效；当前尚未接通，不把 GPU 调用环境当成音频已完成。
- 游戏资源入口统一 `ux0:/data/mhxx/data`；日志父目录不变。VPK没有游戏资源，资源ZIP与程序VPK也分开交付。

## 构建状态

**目录／构建与 `ux0:/data/mhxx/data` 新入口已落实，不回退旧根。** 已测用户底座入口为arbiter-caller；当前新源入口选内部startup-continuous，不能混用两者实机结论。父新根运行caller736／wrapper388／服务514／核心675／前缀138／ARM产物34通过，生成路径真实写全局handle／原子恢复opaque栈到0x12AAE4停。最大结构JSON5313B并完整解析，用户已测source927ff...实机至12AAE4；原生成链仍297，新增kernel来源／原子8B回包map API后内部3610／0、TLS／全旧回归及ARM通过；API生产零调用者，不是原SM349执行；Svc2D仍拒，process属性不分配linear堆，部分fine仅mainTLS，BSS/STACK支持known整字内byte操作、无完整VFP/full byte VM，无新original/device，不交此小阶段包。历史12身份／17wrapper及Python工具结果绑定其对应源；当前新包哈希与失败链见实施现状，不借旧结果冒称新实现通过。

有用户回传底座运行日志，不等于游戏流程通过。GPU 桥、音频和五场景仍未完成；不再提供旧探针／uidemo 的构建或安装命令。

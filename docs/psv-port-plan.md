# 当前实施计划（唯一有效队列）

目标与验收见[要求](requirements.md)，事实盘面见[实际状态](implementation-status.md)，基准细节见[MHGURecomp 基准复用](mhgu-recomp-reuse.md)，系统接口角色见 [Switch API 适配](compatibility/README.md)。本页只列当前有效任务；历史留在 `evidence/` 与 Git。

## 任务队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **生成游戏 C 与 ARM 归档：已完成；最终静态接入未完**。已用匹配的 Switch 输入跑项目维护的基准副本 `tools/aot/gen.py`（经 `tools/vita/gen_game.py` 与根 `Makefile` 的 `gen-game`／`vita-game`：`main` 基址 `0x200000`、`sdk` 基址 `0x2400000`、基准 `hle_symbols`，输出到 fresh build 目录），生成全部 main／sdk C 与静态函数表，并连同基准 `tools/gamelib_entry.c` 编成 `libmhgugame.a`（产物见[实际状态](implementation-status.md)）；归档尚未链接进可执行体，生产入口仍是旧解码后端 | 生成 C 与 ARM 静态归档实际存在并可检查（**已达成**）；不改只读参考工程、不提交游戏文件／生成 C（已遵守）。**未达成**：静态链接进生产入口、不再链接旧解码后端 |
| 2 | **32 位地址与内存静态接入**：CPU 访存桥与 backing 已编译接入——`src/aot/include/cpu.h`／`aot_memory.h` 的 LD／ST 按宽度读写并分片、原子访存真实对齐，本地 CPU 路径已去掉固定 `GUEST_BASE` 偏置；`src/platform/vita/aot_memory.c` 用真实 SDK 内存块，复用 `native_mutex` 的 SceLwMutex（细节见[实际状态](implementation-status.md)）。基准 `runtime/` 的 2.5GB heap 与高基址引用仍在未移植代码里，**CPU 头已改，不能再按原样描述**。下一项：把基准 Loader／Kernel 的 region／heap／map 调用与静态 gamelib 入口真正接上，guest 内存容量按实际预算返回 | guest 地址／堆／栈布局落到代码且由真实 map 调用生效；静态链接产物身份明确；不以地址截断替代实际映射，不引入解释回退。当前仅编译接入，未最终链接、未上机 |
| 3 | **Switch 系统接口接 VitaSDK**：按 Switch Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 的语义接真实 Vita 能力（文件、线程、同步、时间、输入、音频）；`plat_*` 只补 OS 抽象的 Vita 实现体；关闭／不链接基准解释回退 | 以构建配置与产物符号证明生产不再链接旧解码后端与解释回退；各接口角色各有真实实现或明确缺口 |
| 4 | **GXM 与音／视频**：按 Switch NVN 后端语义适配原生 GXM，本项目自写 shader；真实音频输出与同步、CG 呈现 | 审查接入代码、编译及产物；画面与声音随第 5 项交用户实机确认 |
| 5 | **CG → 可操作原版菜单** | 用户实机确认：正常 CG 音画、可操作原版菜单带 BGM／音效。这是下一个正常实机节点 |
| 6 | 后续：选档 → 建角 → 进村，及存档读写与所需模块／资源 | 逐项以真实画面、声音与操作验收 |

## 生产入口替换（贯穿第 1—3 项）

当前根 `Makefile` 的 `vita-runtime` → `tools/vita/build_runtime.py` → `src/runtime/Makefile` 仍编旧解码执行器，入口 `src/app/vita_main.c`。替换为生成函数后，须以实际构建配置与产物符号证明未再链接该后端；不以文档声明代替。

## 边界

- 复用优先：基准已有的原函数不在本项目重复手写；本项目既有代码的分类与保留理由见[基准复用](mhgu-recomp-reuse.md)，`references/` 始终只读。
- 输入按已匹配的 Switch pack 推进；所有用户原件保留，不主动改删。
- 资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`、程序 VPK 与纯资源 ZIP 分开，本轮不变。
- 只做当前功能必要的编译／链接／最小核验；不新建测试基座、不扩报告工程、不发按函数停点的复测包，也不做基准 PC／Android 路线的重编译或运行对照。

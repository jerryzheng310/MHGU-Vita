# 实际状态（事实表）

目标见[要求](requirements.md)，任务队列见[计划](psv-port-plan.md)，基准地图见[基准复用](mhgu-recomp-reuse.md)，系统接口角色见 [Switch API 适配](compatibility/README.md)。历史检查数、逐轮失败与代理会话记录不在本页重复，入口见[变动记录](changes.md)与 `evidence/`。

## 1. 盘面

| 项 | 真实状态 |
| --- | --- |
| 代码基准 | `references/MHGURecomp` 存在且只读，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`；按其 AOT 路线（32 位 ARM→C→VitaSDK ARMv7-A／Cortex-A9）移植 |
| 游戏输入 | **已找到匹配 Switch 输入**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`（main 完整 BuildID `fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000`）、元数据 `modules.json`、资源 `updated/romfs/nativeNX/`；原件保留未动，不再等待另行提供 |
| 生成的游戏 C | **实际生成成功**：`make gen-game` 调用基准原 `gen.py`，产出 `main`／`sdk` 全部 chunk C 与两张函数表（gamelib id `2fb783d264799f58`），输出 `build/mhgu-gen/switch-1.4-v3`。基准仓库从不提交游戏文件与生成 C，本项目也不提交；文件数量只是产物事实，不是进度指标 |
| ARM 静态归档 | **实际编译归档成功**：`build/vita-aot-game/switch-1.4-v2/libmhgugame.a`，83,075,980 字节，SHA-256 `82e24278bdd8b87149528d54956504eb7c572ed49ef47d7c346bfb87e4e8ffb8`；384 个对象（main 308／sdk 75／`gamelib_entry` 1）经 `arm-vita-eabi-readelf` 全部为 ELF32／ARM／`Tag_CPU_arch: v7`／`Tag_ABI_VFP_args: VFP registers`，`ar t` 与 `nm` 均 exit 0；`main_fn_addrs`／`main_fn_ptrs`／`main_fn_count`／`sdk_fn_addrs`／`sdk_fn_ptrs`／`sdk_fn_count`／`mhgugame_tables` 七个导出已定义。**这只是游戏码归档，不是最终链接的 ELF，不是可运行 VPK，系统 API 未接入**。证据入口：`docs/evidence/static-native/engine-entry-chain-v1/` 的 `mhgu-aot-generate-v3`、`mhgu-aot-arm-archive-v2`、`mhgu-aot-arm-artifacts-v1/artifact-report.json`、`mhgu-aot-deps-install-v1` |
| 编译器与 SDK 边界 | 实际用**现有 Clang 23.1.3 的 ARM 交叉前端**＋VitaSDK 的 sysroot／头／`arm-vita-eabi-ar`／目标 ABI：`--target=armv7a-none-eabihf -march=armv7-a -mtune=cortex-a9 -mthumb -mfpu=neon -mfloat-abi=hard -std=c11 -O1 -fno-strict-aliasing -ffp-contract=off -fno-math-errno`（hard／neon／thumb 是 SDK `-Q --help=target` 的默认值，非推测）。VitaSDK 自带 GCC 10 首次 ARM 归档**真实失败**于上游 `__attribute__((musttail))` return 与 `__builtin_bitreverse32`；**没有为了编过删 musttail／assert 或伪造 `rbit`**。这不是 PC 游戏编译 |
| 生成代码的 2 条真实告警 | `build/mhgu-gen/switch-1.4-v3/sdk/sdk_011.c:16680` 与 `build/mhgu-gen/switch-1.4-v3/sdk/sdk_048.c:8326`：LDRD 式发射写 `c->r[15]` 与 `c->r[16]`，而 `Cpu.r` 长度只有 16，**是真正越界的生成代码**。未关告警、未改原函数或参考头；仅读到是尾部条件块，**可达性与成因尚未判定**（不称假阳性，也不称已修复），列为后续源代码审查修复项。构建工具产物完成不等于全部游戏源码正确／可运行 |
| 归档内未解决外部符号 | 扣除归档内已定义后仍剩 **67 个**：`rt_*`、`hle_*`、`neon_*`、hook／数学／配置变量等，**不是只剩 rt／neon**。它们是下表系统接口与 runtime 接入的实际缺口 |
| 生成／ARM 构建入口 | **已实际执行**（见上方两行）：`tools/vita/gen_game.py` 与根 `Makefile` 的 `gen-game`／`vita-game`，均要求 fresh 输出目录；产物是静态归档，不是 ELF／VPK。命令与占位输出目录见[环境](vita-environment.md) |
| Vita 生产入口 | **仍是旧解码执行器**：根 `Makefile` `vita-runtime` → `tools/vita/build_runtime.py` → `src/runtime/Makefile`，入口 `src/app/vita_main.c`，仍按 PC 解码执行原指令流 |
| `src/recompiled/` 手写模块 | **未接生产**，且不再沿旧函数链扩展；用途与保留分类见[组件说明](../src/recompiled/README.md) |
| 地址与内存映射 | 未完成：基准 4GB 高基址与 2.5GB heap 须在 32 位 Vita 下重做；高基址截断不是正确映射 |
| Switch 系统接口 → VitaSDK | 未完成：Horizon SVC／nnSDK 与基准 runtime kernel／HLE／services 的对接，以及文件／线程／同步／时间／输入／音频的真实 Vita 实现均未接 |
| GXM／音视频／菜单 | 未完成：按 NVN 语义的原生 GXM 与自写 shader、CG 音视频与同步、原版菜单流程均未接 |
| 五场景（CG／菜单／选档／建角／村庄） | **均未设备验收**；没有可玩第一版，也没有菜单候选 |
| 下一节点 | 原版 CG → 可操作原版菜单（含音效），由用户实机确认 |

## 2. 既有手写代码如何解读

`src/recompiled/` 的组件是采用基准之前逐函数手工还原的产物，各自主机／ARM 结果只绑定**当时那份源码与产物**（受控宿主夹具、可重定位 REL 与符号检查），不是游戏实现，也不是当前主进度；保留而不删除是为了避免损失，不代表接入计划。原始失败、部分应用状态与流程偏差原样保留在 `evidence/`。

与基准的逐函数等价性**未审**：哪些与生成函数重复、哪些可作为通用 PSV SDK 叶复用，只是模块级分类（见[基准复用](mhgu-recomp-reuse.md)），未逐个函数判定，不能写成“已判全重复／全部保留／全部删除”。真实 PSV SDK 叶（文件、互斥）可按新接口复用，但不直接搬原有语义。

## 3. 基准侧已核对的事实

见 [MHGURecomp 基准复用](mhgu-recomp-reuse.md)：Switch MHGU 1.4.0／`NX-NXFP2-a32`／NintendoSDK 4.4.2；`make gen` 经 `tools/gen.py` 产 C；`runtime/main.c` 启动序；游戏码以动态库加载；`cpu.h`／`rt.h` 属 AOT 执行约定而非运行时解码；可选解释回退在 Vita 生产须关闭；`platform.h` 的 `plat_*` 只是 OS 抽象，不是唯一后端，图形／音视频／输入各有后端；影片在基准里也**不是重编译产物**，而走宿主 FFmpeg。基准的 PC／Android 路线已有社区验证，本项目不做其重编译、运行对照或功能夹具。

## 4. 交付与环境

资源根 `ux0:/data/mhxx/data`，日志父目录 `ux0:data/mhxx`，程序 VPK 与纯资源 ZIP 分开；目录名不代表外部系统依赖。历史已测底座包与用户回传日志绑定其当时源码，不绑定当前工作树，也不代表场景验收。本机 SDK／工具链事实见[环境](vita-environment.md)。

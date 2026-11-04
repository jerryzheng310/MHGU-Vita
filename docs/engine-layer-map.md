# 基准模块映射：AOT 生成器 → 生成函数 → runtime 层

基准 `references/MHGURecomp`（只读；审阅快照 HEAD `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）。本页只给**模块级映射与 Vita 侧归属**，不再逐源 VA 证明；原镜像静态证据留在 `evidence/`。复用原则与既有手写模块的保留分类见 [MHGURecomp 基准复用](mhgu-recomp-reuse.md)。

## 1. 生成链

| 阶段 | 基准位置 | 产物／作用 | Vita 侧归属 |
| --- | --- | --- | --- |
| 输入 | Switch MHGU 1.4.0 游戏码（`README.md:30-32`；`docs/STATUS.md:9` 记 `NX-NXFP2-a32`／NintendoSDK 4.4.2，ARM 态） | 32 位 ARM 原函数 | 版本不同：本项目现有输入是 3DS MHXX，只采用其代码基准，不换输入、不宣称资源互换 |
| 生成 | `Makefile` 的 `gen:` → `tools/gen.py` | `generated/main_NNN.c`、`sdk_NNN.c`（每 chunk 头 `#include "cpu.h"`，声明 `void f_<addr>(Cpu *c)`） | 本项目要在本机跑生成并把产物接进 Vita 构建；仓库不提交游戏文件／生成 C，当前无 `generated/` |
| 入口表 | `tools/gamelib_entry.c` | 编译期静态函数表 | 生成函数的接入点；表外形不用于判断执行方式 |
| 加载 | `runtime/main.c` `main → boot → gamelib_load → loader_load → kernel_init → dispatch_init → nn::init::Start`；`runtime/gamelib.c` dlopen／LoadLibrary | 以动态库形态装载重编译后的游戏码 | Vita 改为静态可执行＋自有地址空间；动态库形态与 4GB 高基址／2.5GB heap 不照搬 |

## 2. 运行层

| 层 | 基准位置 | 职责 | Vita 侧 |
| --- | --- | --- | --- |
| 执行约定 | `runtime/cpu.h`（CPU 上下文、`GUEST_BASE 0x10000000000`、`LD*`／`ST*`、`FN_ENTER`）、`runtime/rt.h`（guest 地址布局） | 生成函数访问 guest 内存与上下文的方式，**AOT 约定而非运行时解码** | 需重做 32 位地址与内存规划 |
| services／HLE | `runtime/rt.h` 的服务／端口与 HLE 登记、`kernel_init`／`dispatch_init` | 系统服务、线程／同步与分派 | 与本项目 `src/compat/3ds/`、`src/recompiled/` 既有实现按模块比对（未逐函数审） |
| 平台层 | `runtime/platform.h` 的 `plat_*` ＋ `runtime/platform/{windows,linux}.c` | reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler；OS 抽象接口 | 本项目补 Vita 实现体；Android 已有 arm64 宿主层说明，但我方未实测 |
| 图形／影片 | 依赖 Vulkan＋shaderc＋VMA；subsdk0 影片走宿主 FFmpeg（`docs/STATUS.md:12`，**基准也未重编译它**） | 画面、shader 编译加载、CG 解码 | PSV 换原生 GXM ＋本项目自写 shader ＋ 真实音频与同步；不复制 biko3 shader |
| 可选回退 | `runtime/interp.c`（运行期改动代码／cheats、Forge stub） | 可选解释器 | **Vita 生产必须不链接／关闭**；不影响采用基准 AOT |
| 其他依赖 | SDL3、pthread | 窗口／输入／线程 | 换 PSV 真实输入、原生文件与线程适配 |

## 3. 读法

映射用于安排复用与平台适配，不表示已集成。开发侧审查代码和编译产物，功能由用户上机确认。

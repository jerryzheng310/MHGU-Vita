# 基准模块映射

基准 `references/MHGURecomp`（只读 `c25f1c88…`）。本页给模块级对应关系，状态以[实际状态](status.md)为准。

## 1. 生成链

| 阶段 | 基准位置 | 作用 | Vita 侧归属 |
| --- | --- | --- | --- |
| 输入 | NX-NXFP2-a32、NintendoSDK 4.4.2、AArch32 | 32 位 ARM 原函数 | 已匹配：`references/repacks/switch_pack/updated/exefs/`＋`romfs/nativeNX/` |
| 生成 | `tools/gen.py` | `generated/main_NNN.c`／`sdk_NNN.c`，函数签名 `void f_<addr>(Cpu *c)` | 维护副本 `tools/aot/`；`gen-game` 已跑通，输出在 `build/mhgu-gen/`，生成 C 不提交 |
| 入口表 | `tools/gamelib_entry.c` | 编译期静态函数表 | 与生成 C 一起编进 `libmhgugame.a` |
| 加载 | `runtime/main.c`：`main → boot → gamelib_load → loader_load → kernel_init → dispatch_init → nn::init::Start` | 以动态库形态装载重编译代码 | 改为静态可执行：`src/aot/runtime/{boot,loader,gamelib_static}.c`；不 dlopen、不建第二套 dispatch |

## 2. 运行与系统接口层

| 角色 | 基准位置 | Vita 落点 |
| --- | --- | --- |
| AOT 执行约定 | `runtime/cpu.h`（`Cpu`、`LD*`／`ST*`、`FN_ENTER`）、`runtime/rt.h`（guest 地址布局） | `src/aot/include/{cpu.h,vfp.h,neon_rt.h,gamelib.h,aot_memory.h,rt.h}`；`Cpu` 布局与 offsetof 断言未改；LD／ST 经 `src/platform/vita/aot_memory.c` 的真实 memblock |
| 内核与 HLE | `runtime/rt.h` 的服务／端口登记、`kernel_init`／`dispatch_init` | `src/aot/runtime/{kernel,dispatch,ipc,time,fs,trace}.c`、`src/aot/hle/*.c`；服务面见[Switch API 适配](compatibility/README.md) |
| OS 抽象 | `runtime/platform.h` 的 `plat_*` | `src/platform/vita/platform_vita.c`；`plat_*` 不是唯一后端 |
| 图形 | NVN 后端＋shaderc／VMA | 不做 NVN 翻译：NVN 入口只作场景提取，GXM 自建渲染，shader 自写离线编 GXP（[图形路线](graphics.md)） |
| 影片／音频 | 原版 media（subsdk0 是 nnMedia／OMX；基准走媒体 HLE） | 未实现；`nn::movie` 只有侧表 HLE |
| 输入 | 基准输入后端（宿主 SDL3） | `src/aot/hle/input.c` 接真实 `sceCtrl`，仅 Npad0 FullKey |
| 线程／文件 | pthread 与宿主文件访问 | 原生线程；文件走 `fs.c` 的真实 `sceIo*` |
| 可选回退 | `runtime/interp.c` | 生产不链接／关闭 |

## 3. 读法

映射用于安排复用与平台适配，不表示已集成。哪些已编入归档、哪些只是接口约定，见[实际状态](status.md)；
代码归属与保留分类见[基准复用](mhgu-recomp-reuse.md)。

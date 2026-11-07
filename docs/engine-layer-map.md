# 基准模块映射：AOT 生成链 → 生成函数 → Switch 系统接口 → Vita 落点

基准 `references/MHGURecomp`（只读；审阅快照 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）。本页只给**模块级映射与 Vita 侧归属**，不逐源 VA 证明；原始静态证据留在 `evidence/`。复用原则与既有代码的保留分类见 [MHGURecomp 基准复用](mhgu-recomp-reuse.md)，系统接口角色索引见 [Switch API 适配](compatibility/README.md)。

## 1. 生成链

| 阶段 | 基准位置 | 产物／作用 | Vita 侧归属（状态） |
| --- | --- | --- | --- |
| 输入 | Switch MHGU 1.4.0 游戏码（`README.md:30-32`；`docs/STATUS.md:9` 记 `NX-NXFP2-a32`／NintendoSDK 4.4.2，ARM 态） | 32 位 ARM（AArch32）原函数 | **已备**：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}` ＋ `references/repacks/switch_pack/modules.json`，资源 `updated/romfs/nativeNX/` |
| 生成 | 基准 `tools/gen.py` → 项目维护副本 `tools/aot/` | `generated/main_NNN.c`、`sdk_NNN.c`（每 chunk 头 `#include "cpu.h"`，声明 `void f_<addr>(Cpu *c)`） | 本机生成**已实际执行成功**（`gen-game`，输出到 `build/` 下的 fresh 目录，生成 C 不提交）；产物已接进 ARM 归档一步，通用寄存器对边界修复及当前产物见[实际状态](implementation-status.md) |
| 入口表 | `tools/gamelib_entry.c` | 编译期静态函数表 | 生成函数的接入点，已与生成 C 一起编成静态归档 `libmhgugame.a`（**已归档并静态链接进 production ELF，未设备执行**）；表外形不用于判断执行方式 |
| 加载 | `runtime/main.c` `main → boot → gamelib_load → loader_load → kernel_init → dispatch_init → nn::init::Start`；`runtime/gamelib.c` dlopen／LoadLibrary | 以动态库形态装载重编译后的游戏码 | Vita 改静态可执行＋自有地址空间；动态库形态与 4GB 高基址／2.5GB heap 不照搬。维护副本 `src/aot/runtime/loader.c`（真实 NSO／MOD0、dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS、三 native 视图与 exact-view protect）、`gamelib_static.c`（realm 表＋ABI／gid 校验，不 dlopen）、`kernel.c`／`dispatch.c`（VM／dispatch／线程）、HLE libc／输入 HLE（真实 SceCtrl 采样）、IPC 核心（`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`）、真实 time provider（RTC64／steady／NetworkTick）及 FS／ROMFS provider 已实现并编入归档；`src/aot/runtime/boot.c` 已在库内部把静态游戏表、`kernel_init`／`dispatch_init`／真实 fsRoots／实际 NPDM 与原版 `nn::init::Start` 串起，AOT 生产入口 `src/platform/vita/aot_main.c` 含一次真实 `rt_boot_start` 调用并已静态链接出 production ELF（未执行），历史 `vita-runtime` 目标仍是旧解码器；原始 HID IPC／共享 ring 等实际服务待接；下一项是按实际 SDK init 补真实 AM／GXM／音视频／同步，不造 dummyMain／空成功 stub／假 HID ring；FS 有显式限制。见[实际状态](implementation-status.md) |

## 2. 运行与系统接口层

| 角色 | 基准位置 | 职责 | Vita 侧落点（除注明外均**待实现接入**） |
| --- | --- | --- | --- |
| AOT 执行约定 | `runtime/cpu.h`（CPU 上下文、`GUEST_BASE 0x10000000000`、`LD*`／`ST*`、`FN_ENTER`）、`runtime/rt.h`（guest 地址布局） | 生成函数访问 guest 内存与上下文的方式，**属 AOT ABI 而非运行时解码** | 本地 `src/aot/include/cpu.h`＋`aot_memory.h` 已把 LD／ST 做成宽度感知并分片、原子访存真实对齐、本地 CPU 路径不再用固定 `GUEST_BASE`；`src/aot/include/rt.h` 是维护副本，与本地 CPU 头同目录；原生 backend `src/platform/vita/aot_memory.c` 复用 SDK 叶（Sysmem／LibKernel／ThreadMgr／pthread／libgcc）——**已编入归档；Loader／Kernel／Dispatch 有实现并由 AOT 生产入口经 `rt_boot_start` 静态链接，未设备执行**；Kernel QueryMemory 已从 backed views 派生（含 u64 gap），不再假设 2.5GB heap |
| 内核与 HLE／services | `runtime/rt.h` 的服务／端口与 HLE 登记、`kernel_init`／`dispatch_init` | Switch Horizon SVC、nnSDK 服务、线程／同步与分派的既有实现 | 按 Switch 接口语义接 VitaSDK 真实能力，保留 Switch 调用约定及协议语义，句柄映射到实际 Vita 对象；**Kernel／Dispatch、HLE libc／AEABI、IPC transport（`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`）、真实 time provider（RTC64／steady／NetworkTick）、FS／ROMFS provider 与 NativeService shared lease 已实现编入库**（QueryMemory／protect／map、heap grow／shrink 计账、TLS、pthread 线程、静态 dispatch／Ticks、guest libc、session 生命周期、真实 `sceIo*`、真实 USER_RW lease 与 Horizon 0x13／0x14，以及启动库内部接线），`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍不支持，原始 HID IPC／共享 ring 与 AM／audio 等未实现，FS 有显式限制；启动库已接入 AOT 入口的静态调用链，未设备执行 |
| OS 抽象 | `runtime/platform.h` 的 `plat_*` ＋ `runtime/platform/{windows,linux}.c` | reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler | 本项目补 Vita 实现体：本地 `src/aot/include/platform.h` 与 `src/platform/vita/platform_vita.c` 已加入；**`plat_*` 只是 OS 抽象，不是唯一后端** |
| 图形 | Switch **NVN** 后端 ＋ shaderc／VMA 等宿主依赖 | 命令流、shader 编译与加载、呈现 | **不做 NVN 翻译**：NVN 入口（唯一 import `nvnBootstrapLoader`，477 个 proc／两张表）只作场景提取；渲染能力按 3DS 级自建，shader 项目自写并由 open-shacccg 离线编 GXP，纹理离线预转 ETC1，资产仍用 Switch `nativeNX`；不复制其他项目 shader／GXP。见[图形路线](graphics-architecture.md) |
| 影片／音频 | 原版 media（subsdk0 是 Nintendo nnMedia／OMX 媒体库；基准走媒体 HLE，影片侧用宿主 FFmpeg，**基准也未重编译它**） | CG 解码、音画同步 | 真实音频输出与按时间戳调度的 GPU 呈现；**Native media HLE 未实现**，已知原版 subsdk0 只识别、不 map／执行 |
| 输入 | 基准输入后端（宿主 SDL3 等） | 原版输入采样 | 输入 HLE 已接真实 PSV `sceCtrl` 采样并保留 30 个原名；当前只映射端口 0／Npad0 FullKey，其它 style／id 为 0／noSample，键盘 noSample，无 sensor／actuator handle（消费者 fail closed）；Color／ShowSupport 非 0；面键物理方位／y-up 是 adapter 策略、未上机 |
| 线程／文件 | SDL3／pthread 与宿主文件访问 | 线程、文件读写 | Vita 原生线程；文件走 FS provider 的真实 `sceIo*`（Pread／Pwrite／SetSize／Flush／Devctl 等），ROMFS 按需读原文件、无合成 |
| 可选回退 | `runtime/interp.c`（运行期改动代码／cheats、Forge stub） | 可选解释器 | **Vita 生产必须不链接／关闭**；不影响采用基准 AOT |

## 3. 读法

映射用于安排复用与平台适配，不表示已集成：除“输入已备”“生成 C ＋ ARM 静态归档已产出（含 Loader／静态表绑定、Kernel／Dispatch／VM／native 线程、HLE libc、输入 HLE、IPC／SM 核心、FS／ROMFS provider 与 NativeService shared lease）”“CPU 访存桥／backing 已编译接入”外，上表原始 HID IPC／共享 ring 与 AM／audio 等服务、FS 显式限制、图形／音视频仍未完成，输入仅部分接入且未上机；启动库内部已接线并编入归档，AOT 生产入口含一次真实 `rt_boot_start` 调用且静态链接出 production ELF，但 ELF 未执行、不是 SELF／VPK，也不可运行。已知原版 media subsdk0 只识别不执行，Native media HLE 未实现；未知 mod／subsdk／NRO 明确拒绝。开发侧审查代码和编译产物，功能由用户上机确认；基准的 PC／Android 路线已有社区验证，本项目不做其重编译或运行对照。

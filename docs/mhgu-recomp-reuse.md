# MHGURecomp 基准复用地图与保留评估

基准 `references/MHGURecomp` **始终只读**；本次代码审阅版本为 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`。

> **复用优先。** 基准已有或可由其生成器产出的原函数，不在本项目重复手写。移植代码写在**本项目自己的可维护源**里（引用／移植／适配），不往 `references/` 里写，也不把改动回灌到参考工程。

## 1. path → 角色 → Vita 改造接缝

| 基准路径 | 角色（已核对） | Vita 侧接缝／限制 |
| --- | --- | --- |
| `README.md:30-32`、`docs/STATUS.md:9` | 口径：Switch MHGU 1.4.0、`NX-NXFP2-a32`、NintendoSDK 4.4.2、32 位 ARM→C、Windows／Linux／Android、Vulkan | 输入版本不同：基准是 Switch 1.4.0，本项目现有游戏输入是 3DS MHXX。只采用**代码基准**，不换／不删用户输入，不宣称资源互换 |
| `Makefile`（`make gen GAME=`）、`tools/gen.py` | 生成器产 `generated/main_NNN.c`／`sdk_NNN.c`；仓库从不提交游戏文件与生成 C | 本机当前**没有 `generated/`**，不能说已有一整套可编游戏函数；“生成 → 静态链接进 Vita”是本项目要做的移植任务 |
| `runtime/main.c` | `main → boot → gamelib_load → loader_load → kernel_init → dispatch_init → nn::init::Start` | 入口形态要改成 Vita 静态可执行；启动序与模块初始化按基准对齐后再补 Vita 能力 |
| `runtime/gamelib.c`／`gamelib.h` | 游戏码以 `mhgugame.dll`／`.so` 动态库形态 dlopen／LoadLibrary，带 ABI／id 校验 | Vita 32 位小内存下不照搬动态库形态，改静态链接或自有加载方式 |
| `tools/gamelib_entry.c` | 编译期静态函数表 | 复用为生成函数接入点；**表的外形不是判断执行方式的依据** |
| `runtime/cpu.h`、`runtime/rt.h` | AOT 执行约定：CPU 上下文、`GUEST_BASE 0x10000000000`、`LD*`／`ST*` guest 访存、guest 地址布局 | 属约定而非运行时解码；4GB 固定高基址与 2.5GB heap 不能照搬，须重做 32 位地址／内存规划 |
| `runtime/interp.c` | 可选解释回退（运行期改动代码／cheats、Forge stub） | **Vita 生产必须不链接／关闭**；它是基准可选件，不构成否决基准 AOT |
| `runtime/platform.h` ＋ `runtime/platform/{windows,linux}.c` | OS 抽象 `plat_*`：reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler | 本项目补 Vita 实现体（落点 `src/platform/vita/`）。Android 侧已有 arm64 宿主层说明，**但我方未实测** |
| 依赖 SDL3／Vulkan／shaderc／VMA／FFmpeg／pthread | 窗口输入、图形、shader 编译、显存分配、影片、线程 | PSV 换原生 GXM ＋本项目自写 shader、真实音频与同步、真实输入、原生文件与线程适配。基准的 subsdk0 影片本身**也未重编译**，走宿主 FFmpeg |

**未成立的事**：完整移植没有完成；生成本地 C、Vita 地址规划、`plat_*` Vita 实现、GXM／音频／输入接入都还在[计划](psv-port-plan.md)的队列里。

## 2. 本项目既有手写模块的分类（模块级，未逐函数审）

保留 **不等于**已整合、已兼容或已验收；下列均**未接生产**。

| 类别 | 模块 | 依据与状态 |
| --- | --- | --- |
| **平台适配候选** | `src/platform/vita/vita_io.[ch]`、`native_mutex.[ch]`、`native_arbiter.[ch]`（未验收、暂停）及 `src/recompiled/svc_platform.[ch]` | 文件、互斥与等待后端先核接口再复用；3DS SVC 封装不能直接充当 Switch 服务绑定 |
| **暂停逐函数再造** | `worker_sync`／`worker_dispatch`／`job_worker`、`startup_registry`＋`application_hooks`、`type_registry`／`boot_driver`／`boot_context`／`boot_job` | 这些手写组件覆盖同步、启动登记、hooks、类型及 Job 流程。优先采用基准生成的游戏逻辑，不继续手工补同类原函数；是否有目标平台专用部分值得保留，由接口审查决定 |
| **版本／ABI 需核对** | `application`、`boot_context`、类型登记及所有源自 3DS 的对象布局、服务常量和调用约定 | 按基准实际调用点审查，不按名称建立对应关系；DTI 类型登记也不等于 loader／REL 的模块符号解析 |

**必须避免的误读**：`startup_registry` 与基准的 `hle_register`／`ipc_connect_named_port` **只是名称相近，未证明等价**；不得把名称相似写成已证明的对应关系。现有手写函数**未逐个审阅**，因此不能声称“已全部判重／全部保留／全部删除”。

## 3. 判断执行方式的纪律

寄存器结构体、guest 地址访问、静态函数表都只是 AOT 的**外形**，不能据此判为解释器；反之，基准里确实存在可选解释器 `interp.c`，须按**实际链接与调用路径**判断。Vita 生产要求：无 JIT、无运行时取指／解码、不链接解释回退。

## 4. 其他参考页

模块级映射见 [模块映射](engine-layer-map.md)；真实盘面见 [实际状态](implementation-status.md)；旧 3DS 输入的身份事实见 [3DS 输入简表](mhxx-3ds-pack-analysis.md)（历史资料，不是本基准的输入规格）。

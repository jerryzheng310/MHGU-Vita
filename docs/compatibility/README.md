# Switch 系统 API → Vita 适配索引

接缝索引，不是实现清单。基准：`references/MHGURecomp`（只读 `c25f1c88…`）。
状态以[实际状态](../status.md)为准，本页只记角色与落点。

| 角色 | Switch 侧 | Vita 落点 | 状态 |
| --- | --- | --- | --- |
| 内核调用 | Horizon SVC：内存映射与保护、线程与调度、同步、时间、异常与退出 | VitaSDK 线程／内存／同步；生成函数经 AOT ABI 访问，不执行客户机 SVC | 已实现编入（`src/aot/runtime/kernel.c`）；共享／转移内存等部分入口显式非 0 |
| nnSDK 服务与启动 | 服务登记与 HLE 分派、`nn::init::Start` | 保留 Switch 服务名、端口与调用约定，句柄映射到真实 Vita 对象 | 启动库已实现编入（`src/aot/runtime/boot.c`），当前入口未调用 |
| 文件系统 | Switch 文件与 RomFS 访问语义 | 真实 `sceIo*`（`src/aot/runtime/fs.c`） | 已实现编入；cmd22、journal 递归、同 root 并行挂载等显式非 0。RomFS 兼容层已删除 |
| 线程与同步 | 基准线程、互斥、等待／唤醒原语 | VitaSDK 线程与同步对象（`native_mutex`） | 已实现编入；`native_arbiter` 未验收、暂停 |
| 时间 | 基准时钟与等待超时语义 | `sceKernelGetProcessTimeWide`／RTC64／NetworkTick | 已实现编入（`src/aot/runtime/time.c`） |
| 输入 | 基准输入后端（宿主 SDL3） | 真实 `sceCtrl` 采样 | 已实现编入；仅 Npad0 FullKey，无 sensor／actuator，未实机确认 |
| 音频与影片 | 音频输出与 CG 影片路径 | VitaSDK 音频输出＋同步逻辑 | 未实现；`nn::movie` 只有侧表 HLE（不解码） |
| 图形 | NVN 后端 | 原生 GXM＋自写 shader | 部分：GXM context 与 draw 管线已上真机；场景提取与材质未做 |
| OS 抽象 | `plat_*`（reserve／commit／protect、now_ns 等） | `src/platform/vita/platform_vita.c` | 已实现编入；不是唯一后端 |
| 可选解释回退 | `runtime/interp.c` | 生产不链接 | 配置要求 |

## 规则

1. **保留 Switch ABI，映射 Vita 实现**：客户机协议编号、服务名与返回语义按基准保留，不按名称推断等价。
2. **不伪造成功**：不编造 Result、句柄、初始化、资源、存档、唤醒或未知值；未实现请求 fail closed 并给出可定位原因。
3. **真实设备能力才算接上**：宿主脚本输出、交叉编译产物或文件存在都不算。
4. **不新增接口名**：本页只列角色，具体接口按实现时使用的 VitaSDK 真实 API 记录。

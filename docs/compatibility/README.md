# Switch 系统 API → Vita 适配索引

本页是**接缝索引**，不是实现清单：列出 Switch MHGU 1.4.0 侧的系统接口角色，以及每一项在 PS Vita 上必须落到哪里。**下列角色除注明外全部是“待实现接入”**，没有任何一行表示本项目已经实现或验收。

基准：`references/MHGURecomp`（只读，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）。**唯一主线**是把 Switch 的 Horizon SVC 与 nnSDK 语义接到 VitaSDK 的真实能力上；不引入其它平台的接口协议、句柄常量或“兼容状态”顶替真实实现。

## 角色索引

| 角色 | Switch 侧（基准中的实现位置） | Vita 侧落点 | 状态 |
| --- | --- | --- | --- |
| 内核调用 | Horizon SVC：内存映射与保护、线程与调度、同步原语、时间、异常与退出（`runtime/cpu.h` 的 AOT 上下文、`runtime/rt.h` 的登记与 `kernel_init`／`dispatch_init`） | VitaSDK 线程／内存／同步能力；生成函数经 AOT ABI 访问，不把客户机 SVC 当 Vita 内核指令执行 | 待实现接入 |
| nnSDK 服务与启动 | 基准的服务登记与 HLE 分派、`nn::init::Start` 启动序 | 保留对游戏可见的 Switch 服务名、端口与调用约定，由真实 Vita 能力支撑，句柄做明确映射 | 待实现接入 |
| 文件系统 | Switch 文件与 RomFS 访问语义（打开／读／目录／根路径） | `src/platform/vita/vita_io.[ch]` 一类真实 Vita 文件叶，按新接口核实复用 | 待实现接入 |
| 线程与同步 | 基准线程、互斥、等待／唤醒原语 | VitaSDK 线程与同步对象；通用 PSV SDK 叶（`native_mutex`）可复用，`native_arbiter` 未验收、暂停 | 待实现接入 |
| 时间 | 基准时钟与等待超时语义 | VitaSDK 时间与延时能力，须支撑音画同步的时间轴 | 待实现接入 |
| 输入 | 基准输入后端（宿主 SDL3 等） | PSV 真实输入采样，接在原版动作边界上（见 [单屏与输入](../psv-interaction-spec.md)） | 待实现接入 |
| 音频与影片 | 基准音频输出与 CG 影片路径（影片在基准侧走宿主 FFmpeg，**基准也未重编译它**） | VitaSDK 音频输出＋本项目同步逻辑；GPU 呈现按时间戳调度 | 待实现接入 |
| 图形 | Switch **NVN** 后端：命令流、shader 编译与加载、显存分配（宿主 shaderc／VMA） | 原生 GXM＋本项目自写 shader；不以 CPU 软件渲染降级交付 | 待实现接入 |
| OS 抽象 | `runtime/platform.h` 的 `plat_*`：reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler | 本项目在 `src/platform/vita/` 补 Vita 实现体。**`plat_*` 只是 OS 抽象，不是唯一后端**：图形／音视频／输入各有后端 | 待实现接入 |
| 可选解释回退 | `runtime/interp.c` | Vita 生产不链接、关闭 | 配置要求（生产不得启用） |

## 规则

1. **保留 Switch ABI，映射 Vita 实现。** 客户机的协议编号、服务名与返回语义按基准保留；它们不是 Vita 内核编号。不能仅按名称或常量表推断两端接口等价。
2. **不伪造成功。** 不编造 Result、句柄、初始化、资源、存档、唤醒或未知值；未实现的请求 fail closed 并给出可定位原因。
3. **真实设备能力才算接上。** 宿主脚本输出、交叉编译产物或文件存在都不算；功能由用户在实体 PSV 确认（见[实机确认约定](../vita-smoke-test.md)）。
4. **不新增接口名。** 本页只列角色；具体接口按实现时使用的 VitaSDK 真实 API 记录，不预先声明并不存在的表或已完成项。

历史运行记录、宿主夹具数字与逐轮失败留在 `../evidence/` 与 Git，不在本页保留索引；它们不构成本页任何角色的完成证据。相关当前页：[要求](../requirements.md)、[模块映射](../engine-layer-map.md)、[基准复用](../mhgu-recomp-reuse.md)、[实际状态](../implementation-status.md)、[计划](../psv-port-plan.md)。

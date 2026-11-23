# Switch 系统 API → Vita 适配索引

接缝索引，不是实现清单。基准：`references/MHGURecomp`（只读 `c25f1c88…`）。
状态以[实际状态](../status.md)为准，本页只记角色与落点。

| 角色 | Switch 侧 | Vita 落点 | 状态 |
| --- | --- | --- | --- |
| 内核调用 | Horizon SVC：内存映射与保护、线程与调度、同步、时间、异常与退出 | VitaSDK 线程／内存／同步；生成函数经 AOT ABI 访问，不执行客户机 SVC | 已实现编入（`src/aot/runtime/kernel.c`）；共享／转移内存等部分入口显式非 0 |
| nnSDK 服务与启动 | 服务登记与 HLE 分派、`nn::init::Start` | 保留 Switch 服务名、端口与调用约定，句柄映射到真实 Vita 对象 | 启动库已实现编入（`src/aot/runtime/boot.c`），生产入口候选未 SDK 验证 |
| 文件系统（save／SD） | Switch 文件访问语义 | 真实 `sceIo*`（`src/aot/runtime/fs.c`） | 已实现编入；cmd22、journal 递归、同 root 并行挂载等显式非 0 |
| RomFS／直接文件 | 原版 RomFS 访问协议；端上只直接读转换文件 | 离线转换 `tools/mhxx/vita_assets.py`；`nn::fs` HLE（待实现） | 不读／挂载／构造 RomFS 镜像，不恢复 fsp storage；IStorage 200／202／203 仍 error；MountRom／OpenFile／ReadFile／GetSize ABI 已核，ARC／TEX loader 入口 unknown，HLE pending |
| 资源加载 | ARC／TEX 原版 loader／callback | 待定位 | unknown；不把 native BC payload 冒充 TEX／ARC 返回 guest，不硬猜对象布局 |
| 线程与同步 | 基准线程、互斥、等待／唤醒原语 | VitaSDK 线程与同步对象（`native_mutex`） | 已实现编入；`native_arbiter` 未验收、暂停 |
| 时间 | 基准时钟与等待超时语义 | `sceKernelGetProcessTimeWide`／RTC64／NetworkTick | 已实现编入（`src/aot/runtime/time.c`） |
| 输入 | 基准输入后端（宿主 SDL3） | 真实 `sceCtrl` 采样 | 已实现编入；仅 Npad0 FullKey，无 sensor／actuator，未实机确认 |
| 音频与影片 | 音频输出与 CG 影片路径 | VitaSDK 音频输出＋同步逻辑 | 未实现；`nn::movie` 只有侧表 HLE（不解码） |
| 图形 | NVN 后端（原解析 477 个 proc 名） | 原生 GXM＋自写 shader；NVN 命令一律协议 no-op | 命令面已补齐：**473/477 绑定**，剩 4 个未绑定名是参考自身即 no-op 的 CommandBuffer 名（答 0、不毒化）；标题 GUI 消费回执→GXM 帧已接通并链接，**无实机出画证据**；旧 Scene64 诊断场景曾上真机，不代表原版流程 |
| OS 抽象 | `plat_*`（reserve／commit／protect、now_ns 等） | `src/platform/vita/platform_vita.c` | 已实现编入；不是唯一后端 |
| 可选解释回退 | `runtime/interp.c` | 生产不链接 | 配置要求 |

## NVN 命令面覆盖与毒化策略

原版通过 `nvnDeviceGetProcAddress` 解析的 477 个名字中，`src/aot/hle/nvn.c` 现在绑定 **473** 个；剩下 4 个（`nvnCommandBufferBindTransformFeedbackBuffer`、`nvnCommandBufferBindSeparateSampler`、`nvnCommandBufferSetConservativeRasterDilate`、`nvnCommandBufferSetRenderEnableConditional`）在参考 `cmdbuf.c` 里本身就是 no-op，已列入 `nvn_cb_source_noop_name()` 白名单，共享 stub 答 0 且**不毒化**。审计口径与清单固定在 `build/native-title-v243/evidence/nvn-protocol-gap-audit-v1/stdout.bin`（首轮审计：绑定 429、毒化风险 36）、`nvn-protocol-gaps-inspect-v1/stdout.bin`（36 个 CommandBuffer 入口补齐后：465／毒化 0）与 `nvn-event-family-inspect-v1/stdout.bin`（event 族补齐后：473／毒化 0）。

曾经的风险：`nvn_unimplemented()` 对任何以 `nvnCommandBuffer` 开头、又不在 `nvn_cb_source_noop_name()` 白名单里的名字会 `cmd_mark_failed_guest()` **毒化整段录制**；毒化后 `EndRecording` 回 0，原版帧提交失败，且所有标题 GUI 回执因 `recording_failed` 失效。已证 glyph／粒子走 `nvnCommandBufferDrawElementsBaseVertex`（slot `0x1a41810`／cell `0x1b1fcd8`，命令 kind 1，IB 每 glyph 5×u16 `{i,i+1,i+2,i+3,0xffff}` 配 `SetPrimitiveRestart`），因此第一个字形就会打掉整帧。`41fecba` 把这 36 个名字全部按参考 `runtime/nvn/cmdbuf.c` 的 `NVN/NVNS/PLAIN/PLAINS` 签名实现为协议入口，毒化面归零。

这 36 个条目遵守的取舍（源码里的 POLICY 段为准）：本构建**不执行任何 NVN 命令**，可见画面只来自 GXM 路径，所以未被读取／解释的 payload span 一律只限频记日志、不致命；仅两类仍会毒化，且都有参考依据——(a) 命令缓冲 handle 不可读或非 live（对非 live handle 本来就是 no-op），(b) 取值超出参考自己的表／枚举上限（`stage<6`、storage buffer `idx<16`、image `idx<8`、separate texture `idx<32`、`first+count` 越界、draw 计数为负）。copy／clear／`UpdateUniformBuffer`／barrier／sync／event／dispatch 都不搬运数据、不伪造完成，日志文案明确写“protocol no-op; this build has no NVN renderer”。

`f389be0` 又补齐了 8 个非 CommandBuffer 名，其中 `nvnEvent*` 六项按参考 `objects.c:138-156` 实现：event 的值就住在 memory pool 的 guest 内存里（`+0` storage 地址、`+8` pool 对象指针、`+0x10` offset），**没有 host 记录表也不需要原生 event flag**；`EventInitialize` 逐步校验 event 0x18 可写、builder 0x10 可读、pool 字→`pool_of` 命中且 guest 身份一致、`storage/size` 非零、`offset<size`、`storage+offset` 不溢出且不超 `MHGU_AOT_GUEST_LIMIT`，全部成立才写三个字段并返回 true，任一不成立就诚实返回 false 且**不写任何字段、不伪造地址**（之前共享 stub 答 0 会让原版误判事件创建失败）。`EventGetValue`/`EventSignal` 只读／写该 storage 地址的 4 字节，不合法时限频日志 + 答 0／不写，不 FATAL、不毒化；`EventFinalize` 与 `nvnSyncSetDebugLabel` 按参考是 no-op；`nvnProgramSetSubroutineLinkage` 参考就是裸 `RET(1)`（`objects.c:591`），本项目保持 no-op 并只验 program handle/guest 身份，不存字段、不编译、不声称链接成功，也不改 `SetShaders`/`source_metadata_accepted` 语义。

参考里同族但**原版未解析**的 getter（`nvnEventBuilderGetStorage/GetMemoryPool/GetMemoryOffset`、`nvnEventGetMemoryPool/GetMemoryOffset`）本轮未实现；它们不在 477 个解析名里，共享 stub 答 0 且不毒化，若后续发现原版改用它们再按同一参考行补齐。

## 规则

1. **保留 Switch ABI，映射 Vita 实现**：客户机协议编号、服务名与返回语义按基准保留，不按名称推断等价。
2. **不伪造成功**：不编造 Result、句柄、初始化、资源、存档、唤醒或未知值；未实现请求 fail closed 并给出可定位原因。
3. **真实设备能力才算接上**：宿主脚本输出、交叉编译产物或文件存在都不算。
4. **不把转换格式冒充原容器**：native BC payload 只供端上直接读取，不能当 TEX／ARC 返回 guest；资源 loader 未定位前不写猜测实现。
5. **不新增接口名**：本页只列角色，具体接口按实现时使用的 VitaSDK 真实 API 记录。

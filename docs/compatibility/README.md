# Switch 系统 API → Vita 适配索引

接缝索引，不是完整实现清单。基准：`references/MHGURecomp`（只读 `c25f1c88…`）。
交付、源码批次及构建回执见[原版主线交接](../mainline-handoff.md)，总体验收见[实际状态](../status.md)。**“已编入”不等于设备验收，服务名注册不等于该服务所有命令可用。**

当前交付 **v257／01.14**（源码 `69de80f`，`build/native-title-v243/vpk-v17/`）继承全部前序修复。新日志已越过键盘，在首帧前的未 fenced `nvnSyncWait` 被本端错误 FATAL；现对合法初始对象返回 **FAILED=3**，不造完成信号，并支持原 renderer 的合法 CPU-flush fence 位。父会话亲自处理，无子代理。435 ARM 对象严格编译／生产链接、629 HLE／27 服务名称及包字节／CRC 核验通过；超大 nvn.c 的 LSP 覆盖受限，不称 LSP clean。**原版首帧→CG→可操作菜单含音效仍未验收，不宣称整个黑屏问题已解决**。日志只配相同版本 ELF；旧交付目录本次已不在，不推测原因，已保存的生产 ELF 仍按 SHA 定名。IME、焦点／挂起、FSP22 及联网能力仍需分别落实，不能称“全部 Switch 服务已适配”。

| 角色 | Switch 侧 | Vita 落点 | 当前边界 |
| --- | --- | --- | --- |
| 内核调用 | Horizon SVC：内存、线程、同步、时间、异常与退出 | `src/aot/runtime/kernel.c`；句柄经 runtime 类型对象映射到 Vita 后端，不直接把客户机编号交给内核 | 已编入；部分共享／转移内存入口明确非 0，不执行客户机 SVC／动态取指 |
| nnSDK 服务与启动 | 服务登记、CMIF 对象与 HLE 分派、`nn::init::Start` | `src/aot/runtime/{boot,ipc,loader}.c` | 生产入口已过 VitaSDK 编译／链接；27 服务名称／629 HLE 不是完整功能覆盖；原启动仍待设备验证 |
| 本地账号／启动参数 | 预选 UID、用户档案、BAAS manager | `src/aot/hle/{am,misc}.c`：唯一稳定本地 UID、只读 IStorage／Accessor、真实 Service 引用 | 本地用户可打开的协议链已编入；Nintendo 网络账号不可用，经原 SDK 分支返回 false，不造网络 ID／令牌，不把 PSN 等同 Nintendo 账号 |
| 文件系统（save／SD） | Switch 文件／目录与存档挂载 | 真实 `sceIo*`、HostFs journal（`src/aot/runtime/fs.c`） | AM20 真 stat／mkdir；51／53 校验本地身份及属性并保持 `save_0`，只读缺目录不创建。FSP22 未证创建 ABI、同 root 并行挂载等仍明确失败；不迁移既有存档、不虚称 Switch 配额 |
| RomFS／直接文件 | 保留调用接缝，端上只读转换文件 | `src/aot/hle/fs_mount.c`＋离线 `tools/mhxx/` | MountRom 转到已配置直接文件根，相关读文件 ABI 已接；不读／挂载／构造原 RomFS 镜像，fsp storage 200／202／203 仍拒绝 |
| 资源加载 | ARC／TEX 原版 factory／loader | `native_resources`、CPU store、TTX 与原 factory fall-through | 已接标题／resident 资源路径；多级 TEX 保留原 factory，字体动态图集独立更新。未知格式拒绝，不把 native BC payload 假扮原容器；端到端资源消费未验收 |
| 线程与同步 | 线程、互斥、条件等待、句柄唤醒 | VitaSDK pthread／cond 与原生事件后端 | 后续源码只将 ETIMEDOUT 映 R_TIMEOUT，其它 native wait 错误映 R_INVALID_STATE，保留清链与锁边界。`native_arbiter` 暂停，不恢复；未称同步全覆盖 |
| 时间 | 时钟、期限与超时 | `sceKernelGetProcessTimeWide`／RTC／NetworkTick，`src/aot/runtime/time.c` | deadline 的 REALTIME 与本机 SDK timed-wait 折算时基已静态核对一致，不切 MONOTONIC condattr；亚毫秒边界等未设备验证 |
| 系统设置 | 当前语言、语言枚举及系统信息 | `set.c` 共用 `sceAppUtilSystemParamGetInt` provider，AM21 调同一 getter | 12 映射及 en-US fallback 不变；18 项为协议表，非游戏资源清单；语言列表 checked copy。Region／固件等仍是兼容模型，不声称真实 Vita 查询或资源 locale 已验 |
| applet／生命周期 | 原系统 applet、策略登记、主动 Exit | `am.c`；后续主动 Exit 接既有 `plat_exit → sceKernelExitProcess` | 六条启动策略 setter 不是空对象错误；真实焦点／挂起事件及消费者未接。未知 library applet 明确失败，不能只存 flag 就称支持 |
| 软件键盘 | InlineKeyboard／系统文本输入 | 目前仅原 SDK 自有“初始化不可用”分支 | 首帧前可选初始化返回 false，不造 ready／回调；Vita IME 与角色命名仍未实现 |
| 好友／后台内容 | friend creator／IFriendService、BCAT 对象 | `misc.c`：真工厂、per-service completion event、native readable copy 与 owner 生命周期 | friend 无已接受异步任务，不造完成信号／好友列表；NotificationService／Daemon／在线未实现。BCAT 工厂返回真对象，缺缓存按原游戏接受的 0x67A 返回，不造缓存或进度 |
| 输入 | Npad FullKey | 真实 `sceCtrl`（`src/aot/hle/input.c`） | 仅 Npad0 FullKey，无 sensor／actuator；无硬件键盘时输出严格 0x30B 空客户端状态，不复制 0x38B ring 元素，不关原轮询；见 [HID ABI](../formats/switch-hid-state.md)。菜单操作未设备验收 |
| 音频与影片 | audout／audren REV4、原 `nn::movie` 接缝 | Vita 音频输出、AVC／AAC 与原影片捕获／present | 已编入；独立 v16 movie05 已验收，**不是**游戏内 movie00 或菜单音频验收；两 MAIN port 共存及转场仍待验证 |
| 图形 | NVN 入口只作协议与原 draw 消费观察 | 原生 GXM＋自写／离线 GXP，不做 NVN 通用翻译 | **473/477 绑定**，其余 4 个按参考 no-op 不毒化；GUI／glyph 同帧队列已接；后续 `cfc7fa3` 补 worker 消费入口、单 CPU producer→main GPU emitter 交接，并在原 `nv::InitializeGraphics` 处准备唯一 GXM，已严格编译链接，由 v255 引入、后续继承。`69de80f` 修初始 sync 错误返回／CPU-flush 位，GXM 真 Finish 与 lease 边界不变（[同步 ABI](../formats/nvn-sync.md)）。原版出画未验收；实体 Scene64 原资源诊断已验收，不代表原启动 |
| OS 抽象 | `plat_*`（reserve／commit／protect、now_ns 等） | `src/platform/vita/platform_vita.c` | 已编入，不是唯一后端；主动退出不等于系统焦点／挂起已完成 |
| 可选解释回退 | `runtime/interp.c` | Vita 生产禁止链接／启用 | 配置要求；AOT 寄存器上下文／静态函数表本身不构成解释器证据 |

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

# MHGU-Vita 文档入口

**路线：逆向原版引擎函数、数据和控制流，静态还原／转换为代码，由VitaSDK编译成PSV原生程序。** 不使用JIT，也不以逐指令3DS解释器作为最终生产方案。

第一版仍是原版CG → 菜单 → 选档 → 创建角色 → 进入村庄，包含CG音画同步、菜单／村庄BGM和必要音效。资源 `ux0:/data/mhxx/data`，程序VPK／纯资源ZIP分开；图形走PSV GPU／原生GXM，不以软件渲染或伪菜单替代。

## 当前口径

**没有可玩的第一版或菜单候选。** 现有Vita构建仍链接A32解释后端，原生替换尚未完成；旧后端仅保留作历史／宿主对照，不再继续补指令／服务停点，待补349读取观察器组暂停。

首个[SDK原生C切片](../src/recompiled/README.md)已完成有界内部验证：187项受控宿主检查零失败，VitaSDK ARM对象／可重定位链接及隔离门通过，无旧解释器依赖。生产平台绑定与游戏入口尚未接通；下一步核实外层调用链并接真实原生实现，平台胶水不算引擎玩法已恢复。下一正常用户实机节点仍是原版CG→可操作菜单，含同步、BGM／音效和GXM，不逐bug发停点包。

| 文档 | 用途 |
| --- | --- |
| [目标与硬性要求](requirements.md) | 静态原生路线、原版流程与验收边界 |
| [当前实施计划](psv-port-plan.md) | 原函数恢复、原生链接及资源／GXM／音频主线 |
| [实际状态](implementation-status.md) | 历史后端证据、未验收候选与原生未实现部分 |
| [引擎／具体类型／平台分层](engine-layer-map.md) | 职责、归属置信边界、已移植与仅静态定位、规范启动图、真实调用证据及已纠正判断 |
| [本机环境与资源布局](vita-environment.md) | 已核实SDK、离线工具链、调用环境和旧加载器输入 |
| [重大变动记录](changes.md) | 静态原生路线、原生切片、分层结论与实际验证边界及历史 |
| [AGENTS.md](../AGENTS.md) | 编排、正式验证、实际副本、提交及模型规则 |

## 主体工作优先

以[要求§1.1](requirements.md#11-开发优先级完成主体移植不以测试工程替代)为准：优先原版引擎静态还原、原生调用链、资源、GXM、CG音视频和实际流程，不用测试／检查器／报告数量替代移植进度。只保留必要编译、链接、最小核验与风险回归，不另建通用测试工程。

应用函数链与真实PSV同步之后，原生回调槽／模式选择、端口名锁存及原子标志也已接入默认链，最终宿主／ARM对象和SDK可重定位链接通过；没有新增测试工程。平台绑定、构造函数及实际引擎／资源入口仍未完整接通，当前Vita入口仍用旧解释器，没有原生游戏或CG／菜单运行结果。功能边界与下一主体工作见[状态](implementation-status.md)及[计划](psv-port-plan.md)。

在此之后新增有界原生类／类型描述符注册表核心 [`type_registry.[ch]`](../src/recompiled/README.md)：自有构造前根与256桶，无解释器依赖，父正式宿主与ARM六项门禁均退出0，ARM REL只缺标准C的`memset`。该模块又补齐`83FB80/83FC40`的稳定名称排序和递归子树排序，保持桶链、父指针、ID及登记状态不变；宿主／ARM编译、SDK链接与小型受控宿主核验通过。它不是追加的SDK getter／wrapper，也不表示构造函数批次、类符号、工厂或模块／资源已经接通；当前Vita入口仍链接旧解释器。

在此之后新增有界原生启动驱动 [`boot_driver.[ch]`](../src/recompiled/README.md)：三个原函数体（运行字复位、创建并存储、运行循环）已按原序落为普通C，与既有注册表同批编译，父正式八项宿主／ARM门禁均退出0，ARM REL导出11个公共符号且只缺标准C的`memset`。实际执行过的只有受控原生宿主夹具：工厂／step／退出回调与登记的描述符都是夹具，不是原版`Festa`实现；规范启动图的具体类型按静态证据收敛为`sFestaMain`，而`sFestaApplet`仍属启动未证明。它不表示具体构造体、所需平台能力、运行期precreate、子对象派发或原版工厂／step已接通，当前Vita入口仍用旧解释器。

后续有界原生启动上下文 [`boot_context.[ch]`](../src/recompiled/README.md) 已把`0x0012ACD8`构造与`0x00127F24` prepare的控制流按原序落为普通C：原生标记、C11原子初始化、256个原生指针槽、8项必需平台能力与2个错误报告入口，已知getter直接调用类型化原生查询；缺依赖不撤销先前写入，prepare只在完整完成后发布。查询使用调用方拥有的独立`0x00D3FA8C`字，原生对象不按20字节源包分配；`FFFFFFFF`仅作已证实的只读初值，不冒充查询回复。8项平台能力、2个错误报告与具体`sFestaMain`构造／工厂／step仍未实现，当前Vita入口仍用旧解释器。

在此之后新增有界原生Job簇 [`boot_job.[ch]`](../src/recompiled/README.md)：九个原函数体（`8357F8`构造、`8358DC`分配并追加、`834DE4`包装、`835890`释放、`8358C4`身份复位、`12C4D4`选择器、`B15F50`默认初始化、`881598`／`881414` owner读写）落为普通C，`boot_context.h`只加最小公共`mhxx_boot_child`类型化操作／release与环境。描述符是56源字节的类型化记录而不是14个标量字，原生DTI保留打包位23..28与完整ID参数（id 0不禁止）；请求同时携带原版92字节／对齐16／完整ID与原生Job尺寸／对齐，不搬原记录blob、原始虚表或运行期分派；默认记录在每次构造中读取，根调用点`881FF8`的owner指向真实调用方`084/1C0`字段，名称`JobThread`已证明。父`boot-job-compile-v3`共21阶段退出0（宿主8、ARM9、SDK REL/nm与真实SDK libgcc REL/nm），仅标准C`free/malloc/memcpy/memset`未解析；受控宿主`boot-job-smoke-v3`链接／运行退出0、537项PASS，但分配器只用合成`aligned_alloc/free`，不是生产堆／线程／OS／游戏，`NativeTypeRegister`只建合成夹具DTI而不是`DB0878`。限制：无生产分配器、OS线程、调度器、Main、GXM、音频、菜单或游戏验收；生产Vita入口仍用旧解释器，无VPK／设备／原镜像／ARM／游戏执行；`881FF8`、线程／时钟、JobThread所需Main／资源与完整基类、`1CC4DC/1CBDA4`未还原，下一正常实机目标仍是原版CG→可操作原版菜单＋音频。

新的有界原生worker三前置 [`job_worker.[ch]`](../src/recompiled/README.md) 已把`88052C` worker状态构造、`12C53C`栈子对象构造与`12C4F0`栈分配落为普通C：类型化线程／事件引用为ABSENT NULL，源未写字段不memset，槽5按u32回绕把16KiB请求扩为20KiB，并区分正常NULL分配失败与原生INCOMPLETE／待处理所有权。父变更TU宿主／ARM、SDK链接与符号四项全0，受控宿主550项PASS但仅合成分配器；不创建线程／事件，不伪造时钟或SceUID。`8815A0`真实R1=1与`881FF8` worker依赖已证，下一步是真正worker创建／编译入口，仍无VPK／设备／CG／菜单结果。

新的有界原生worker同步与派发 [`worker_sync.[ch]`](../src/recompiled/README.md)、`worker_dispatch.[ch]`（并修改`job_worker.[ch]`）把worker事件字段改为两个32位原子字——状态位＋gate，不再是内核句柄指针；guard的owner为C11 `_Thread_local`标记地址、depth为原子u32，gate快／慢路径与事件、WAIT／SIGNAL／CLEAR状态规则按源`2E5AD8/12D9C8/12EEB0`还原。任务派发用不可变编译绑定＋真实原生接收者＋raw32参数，生产先self→2字64计数→binding→参数，消费先自增、invoke前清binding、成功或ABSENT后无条件self NULL；`1CC218`的池指针＋`{1CC4A0,0}`对子已按raw纠正，源`1CC4A0`未绑定。源SVC22的kernel R0忽略、worker等待ALL阈值0、timeout非真实时钟；provider未绑定即在既有写入后以INCOMPLETE停在阻塞VA并保留guard，真实Vita Wait/Wake后端未实现，属未还原平台叶子。父`worker-sync-dispatch-compile-v2`十项全0，但C11 TLS只有真实SDK `libpthread`＋正常内核桩解析8项weak pthread，`vitasdk_get_tls_data`等Crt支持仍部分未定义，不是最终ELF；`smoke-v2`宿主165项PASS但只是合成宿主仲裁者，无真实内核等待／线程／事件／PSV／原ARM／游戏。生产Vita入口仍旧解释器，无新VPK；下一正常实机仍是原版CG→可操作原版菜单＋音频。

## 证据分类

- 旧用户实机日志只绑定source927ff…与`0x12AAE4`底座，不是游戏画面／音频。
- 服务解释后端候选曾有5407项宿主检查、0失败；后补全量覆盖代码仅C11语法通过，整项未验收／未提交，E观察组未实现即暂停。不是原镜像、静态引擎或新设备运行。
- 旧map基线见[历史接受](evidence/runtime/srv-bootstrap-c-v1/map-accepted-result-v1.md)，其ARM结果只绑定当时源码，不能外推到未验收工作树。
- 历史资源复制、包和日志说明见[旧底座指南](vita-smoke-test.md)，本次不请求重新安装测试包或重打资源。

## 按实际实现需要查阅

- [原始3DS输入事实](mhxx-3ds-pack-analysis.md)
- [3DS与资源约束](mhxx-3ds-vita-feasibility.md)
- [资源格式](formats/arc-tex-mod-mrl-lmt.md) · [CRO](formats/cro.md)
- [单屏与原版输入要求](psv-interaction-spec.md)
- [既有兼容模型资料](compatibility/README.md)

不再以扩大宿主服务覆盖、报告或探针数量作为主线。只参考指定VitaSDK与biko3-vita调用环境，toolchains仅离线；shader本项目重写，不复制参考工程或扩外部模拟器研究。

## 历史与工作纪律

旧Switch／第三方recomp路线页已从活动docs移除，实际原件在备份；这不等于禁止用户此次明确要求的**本项目原版引擎静态原生还原**。不重新引入这些旧页或第三方路线，历史[审计](reference-audit.md)只作追溯。证据、原始资源、用户debug、旧包与失败不删除、不追改。

复杂编程交DeepSeek；简单局部任务交Qwen3.8 Flash且每次显式`:xhigh`；27B停派。每项完整验收后独立commit，未验收代码不夹带。部分资料本地／被忽略，干净克隆不一定齐全，不改忽略规则掩盖。

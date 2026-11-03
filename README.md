# MHGU-Vita — 原版MHXX（3DS）到PS Vita的静态原生移植

**路线：逆向原版引擎的函数、数据与控制流，静态还原／转换为代码，由VitaSDK编译为PSV原生程序。** 不使用JIT，不把逐指令3DS解释器包装成静态引擎，不以替代引擎、串流或伪菜单交付。

## 目标与现状

第一版：**原版CG → 菜单 → 选档 → 创建角色 → 进入村庄**，包含CG音画同步、菜单／村庄BGM与必要音效。图形走PSV GPU／原生GXM，shader本项目重写，不用CPU软件渲染替代。

**目前没有可玩的第一版，也没有菜单候选。** 现有Vita构建仍链接运行时取指／解码的A32后端，原生替换尚未完成。该后端保留作历史／宿主对照，不再按补指令或服务停点扩展为产品；待补的349读取观察器组暂停。

首个有界SDK原生切片已通过内部验收：两个原函数的19条指令＋2字面量已静态还原为普通C，**187项受控宿主检查、0失败**，VitaSDK ARM对象／可重定位链接和符号门禁通过，不依赖旧执行器。源码与溯源见[原生切片](src/recompiled/README.md)。它没有生产服务绑定或游戏入口，不是引擎玩法已恢复；当前游戏程序也尚未改为此路线。新的应用启动范围见下文及[计划](docs/psv-port-plan.md)。

应用启动／生命周期与注册表已完成有界C还原，并接入真实PSV轻量互斥量。后续原生回调槽、模式选择、端口名锁存及原子标志已接入默认函数链，最终宿主／ARM对象与真实SDK可重定位链接通过，未链接旧解释器；详见[原生回调实现](src/recompiled/application_hooks.c)与[状态](docs/implementation-status.md)。这不是可执行游戏或设备结果：仍缺平台调用边界、构造函数、实际引擎／模块与资源接入，当前Vita入口未替换，CG／菜单尚未运行。

新的有界原生类／类型描述符注册表核心 `src/recompiled/type_registry.[ch]` 已把原版注册、名称哈希与ID查表还原为普通C，使用自有的构造函数前根与256个桶，不含取指器、CPU寄存器数组或guest访存；父正式六项宿主／ARM门禁全部退出0，ARM REL只缺标准C的`memset`。同模块后续补齐原版`83FB80/83FC40`稳定名称排序与递归子树排序，只重排父子链、不改桶链；新宿主／ARM编译、SDK链接与受控宿主核验通过，实际基类调用仍只有静态证据。这是引擎侧类元数据基础：官方类名未证明，1783项构造表、引擎Main与模块／资源仍未接线，也没有执行原镜像／ARM／设备；CG／菜单／GXM／音频与五场景仍未验收。

新的有界原生启动驱动 `src/recompiled/boot_driver.[ch]` 把原版运行字复位、创建与运行循环三个完整函数体还原为普通C，不搬原ABI记录、不做源VA／虚表／地址分派强转。父实际执行的八项宿主／ARM门禁全部退出0，新驱动与既有注册表同批编译链接，ARM REL导出11个公共符号且只缺标准C的`memset`；实际跑过的只是受控原生宿主夹具，其工厂／step／退出回调与登记描述符都是夹具，不是原版`Festa`类的实现。规范启动链的具体类型已按静态证据收敛为`sFestaMain`，但原版工厂、具体构造体与step仍未原生实现，所需平台能力、运行期precreate与子对象派发、1783项构造表仍未接线；当前Vita入口仍链接旧解释器，CG／菜单／GXM／音频与五场景未验收。

新的有界原生启动上下文 `src/recompiled/boot_context.[ch]` 已把`0x0012ACD8`构造与`0x00127F24` prepare的控制流按原序落为普通C：原生标记与C11原子初始化、早发布、flags／计数／256个原生指针槽、8项必需平台能力与2个错误报告入口、已知getter及模式30；缺依赖只停在对应原VA且不回滚先前写入，prepare仅在实际完成后发布。已知查询getter改为直接走类型化原生请求，独立`0x00D3FA8C`字在帧设置后才加载，`100B7C`跨重启保存输出并在关闭后返回原查询RC。8项平台能力、2个错误报告与具体`sFestaMain`构造／工厂／step仍未实现，当前Vita入口仍链接旧解释器；父实际证据只是编译与受控宿主夹具，详见[状态](docs/implementation-status.md)与[源码说明](src/recompiled/README.md)。

新的有界原生Job簇 `src/recompiled/boot_job.[ch]` 已把九个原函数体（`8357F8` 构造、`8358DC` 分配并追加、`834DE4` 包装、`835890` 释放、`8358C4` 身份复位、`12C4D4` 选择器、`B15F50` 默认初始化、`881598` owner读、`881414` owner写）落为普通C；`boot_context.h` 只增加最小公共 `mhxx_boot_child` 类型化原生操作／release与环境，并修正编译器实际报出的文件作用域前置tag缺陷。描述符是56源字节的类型化记录而不是14个标量字：借用名称／owner、4个编译期成员绑定与3个尾部；另有最小类型化子对象基类、64个类型化分配器引用，原生DTI保留打包位23..28与完整ID分配参数（id 0不被禁止）。分配请求同时携带原版92字节／对齐16／完整ID和原生Job的尺寸／原生对齐（≥16），不搬原记录blob、原始虚表或运行期分派。默认 `B15F50` 在零环境与环境初始化后显式一次执行，一次性守卫先于写入；每个构造读取自有可变的默认记录，只读对是 `C897A8` 而不是 `D897A8`，空名数据在 `D63601`。根记录调用点 `881FF8` 的member0由 `881598` 读、member2由 `881414` 写，member1／3不存在，tags为6／80，名称为 `JobThread`；owner指向真实调用方 `084/1C0` 字段，setter先看容量、0→1、无符号最小值、>1钳为1、写 `084` 并保留owner身份。

顺序按原版：修复后的构造为kind→key→flags，复位为member `0040`→words `50/54/58`→member `0048`；创建先检查计数；计数≥256时容量已满，直接返回COMPLETE／has1／NULL，不调用分配器。另一种NULL来自分配器：其COMPLETE／has1／NULL会在原 `835944` 解引用，因此这一分配失败路径才返回原生INCOMPLETE／has0；每份分配回复元数据即使失败／has0也定义，源Result单列，保留实际非COMPLETE状态与待处理的自有存储，不自动释放或回滚。构造与Kind／key在DESC之前，完整DESC实际完成后才做PRED拷贝检查（新调试点 `835964`），flags更晚；回调后重载计数，槽写入前自增；包装写原始 `0050=1` 而不是浮点1.0。释放先重置操作，再重载当前DTI／槽分配器，最后按原生指针＋大小释放；释放后不读，也不自动减计数或移除槽。缺原生可调用成员／默认／释放时停在缺口，不伪造源3DS结果、成功或数据。

父实际证据：`boot-job-compile-v3/compile-report.json` 共21阶段全部退出0（宿主8、ARM9、SDK REL/nm与真实SDK libgcc REL/nm），仅标准C `free/malloc/memcpy/memset` 未解析；对齐取模的 `__aeabi_uidivmod` 由SDK libgcc解析，不是运行期CPU解码。`boot-job-smoke-v3` 的受控宿主链接与运行均退出0、537项PASS，但分配只用合成 `aligned_alloc/free`，不是生产堆／线程／OS／游戏；`NativeTypeRegister` 只创建合成夹具DTI，不是 `DB0878`。计数在槽写入前自增只有静态证明，没有回调观测；DTI id 0与通用release桥未测。

限制：没有生产分配器、OS线程、调度器、Main、GXM、音频、菜单或游戏验收；生产Vita入口仍链接旧解释器，没有VPK构建、设备、原镜像、ARM或游戏执行。`CG→可操作原版菜单＋音频`仍是下一正常实机目标；`881FF8`、线程／时钟、JobThread及其所需Main／资源依赖、完整基类与 `1CC4DC/1CBDA4` 都未还原，不发停点包。`JobThread` 名称与描述符已证明，但不表示线程在运行，也不以伪NULL补齐必需子对象。

新的有界原生worker三前置 `src/recompiled/job_worker.[ch]` 已把`88052C` worker状态构造、`12C53C`栈子对象构造与`12C4F0`栈分配落为普通C：C11类型化线程／事件引用以ABSENT NULL初始化，源未写字段保持原样，固定LIVE槽5按u32回绕公式把16KiB请求扩为20KiB，并区分正常NULL分配失败与原生INCOMPLETE／待处理所有权。父变更TU宿主／ARM、SDK链接与符号四项全0，受控宿主550项PASS（仅合成分配器），不创建线程／事件、不伪造时钟或SceUID。`8815A0`真实R1=1与`881FF8` worker依赖已证，下一步是真正worker创建与编译入口；仍无VPK／设备／CG／菜单验收。

新的有界原生worker同步与任务派发 `src/recompiled/worker_sync.[ch]`、`worker_dispatch.[ch]`（并修改`job_worker.[ch]`）已把worker事件字段改为两个32位原子字——状态位＋gate，不再借用内核句柄指针；guard的owner是C11 `_Thread_local`标记地址、depth为原子u32且只用分离load／store，gate快路径正v→−v CAS、慢路径负`v−1`登记后等待、唤醒`1−v`、释放仅`>1`唤醒一，flag1粘滞／flag0一次性，WAIT／SIGNAL／CLEAR按`2E5AD8/12D9C8/12EEB0`状态规则。任务派发用不可变编译绑定＋真实接收者＋raw32参数，生产`880A44`先self→2字64计数→binding→参数，消费先自增再选EmbeddedPending、invoke前清binding、成功或ABSENT后无条件self NULL；`1CC218`是池指针`C51040`后接`{1CC4A0,0}`，先前内联Pair推断已纠正，源`1CC4A0`未绑定。源SVC22的kernel R0被忽略；worker等待按ALL阈值0、timeout 0不是真实时钟；provider未绑定即在既有写入后以INCOMPLETE停在阻塞VA并保留guard，真实Vita Wait/Wake后端本批未实现。内存次序是C11 acquire/release的原生适配，不是原ARM屏障事实。父`worker-sync-dispatch-compile-v2`十项全0（宿主3＋ARM3＋SDK REL/nm＋真实SDK pthread REL/nm），但C11 TLS的emutls weak pthread虽由真实SDK `libpthread`及正常内核桩解析8项，`vitasdk_get_tls_data`等Crt／libc支持仍部分未定义，不是最终ELF、未验证逐线程TLS运行；`worker-sync-dispatch-smoke-v2`宿主0、165项PASS，只有脚本化合成宿主仲裁者，无真实内核等待／线程／事件／PSV／原ARM／游戏。生产入口仍旧解释器，无新VPK；下一正常实机仍是原版CG→可操作原版菜单＋音频。

**继续优先完成主体移植代码，不扩大测试、检查器、报告或孤立SDK包装器。** 沿实际引擎／模块调用链推进资源与图形／音视频，只保留必要核验。完整要求见[要求](docs/requirements.md)。

下一正常用户实机节点仍为**原版CG→可操作原版菜单，含同步、BGM／必要音效与GXM画面**，不按单bug或函数停点反复发包请用户测。

## 资源与交付

- 游戏资源统一外置 `ux0:/data/mhxx/data`；日志在父目录 `ux0:data/mhxx`。
- 程序VPK与纯资源ZIP／目录分开，用户原始资源不进VPK，资源包也不夹带VPK。
- 当前加载器只读三启动文件，完整RomFS／CRO、CG、音频、图形、输入与存档尚未贯通；目录复制不是游戏运行验收。
- 本次路线调整不覆盖资源、用户debug、旧包或历史失败，也不请求重新安装旧测试包。

## 历史检查点，不是静态引擎验收

- 用户旧底座实机日志绑定source `927ff6969695f59f7ad69abed951b745fa1549db27d64b0e4dd92cdb04b420b1`，只到`0x12AAE4`，不是游戏画面／音频验收。
- 新服务解释后端候选曾有**5407项宿主检查、0失败**；后补覆盖仅C11语法检查，整项未验收、未提交。这不是原镜像、静态原生引擎或新设备执行。
- 旧已接受map基线及各自ARM结果见[历史接受记录](docs/evidence/runtime/srv-bootstrap-c-v1/map-accepted-result-v1.md)，不能绑定到新工作树。
- 历史资源目录／程序包在 `build/vita-deploy/arbiter-caller-data-root-v1/`；文件身份与用户日志说明见[状态](docs/implementation-status.md)、[历史复制指南](docs/vita-smoke-test.md)。旧96366B底座VPK不是菜单候选。

## 文档与执行规则

[要求](docs/requirements.md) · [当前计划](docs/psv-port-plan.md) · [实际状态](docs/implementation-status.md) · [本机环境](docs/vita-environment.md) · [变动记录](docs/changes.md) · [AGENTS](AGENTS.md) · [文档入口](docs/README.md)

复杂编程／调试交DeepSeek，简单局部任务交Qwen3.8 Flash且**每次显式`:xhigh`**；27B停派，父会话审查与正式执行，不改全局配置。已有文件先保存实际字节／SHA／mtime，失败保留；每项完整验收后独立commit，不夹带未验收运行时代码，不擅自push。

原始字节分析、生成宿主验证、交叉编译与设备运行分别记录；不以测试数或VPK存在冒充游戏进度，不承诺未经实测的工期／帧率。部分本地资料未纳入版本控制，干净克隆不一定齐全，不通过改忽略规则掩盖。

# 实施现状：转静态原生路线，原版菜单尚未贯通

目标见[要求](requirements.md)，有效任务见[计划](psv-port-plan.md)，历史变动见[记录](changes.md)。用户明确要求逆向原版引擎并静态编译成PSV原生程序，不以JIT或逐指令3DS解释器交付。当前Vita构建仍链接A32解释后端，**尚未完成原生替换**；仅修改文档不能称为架构已经迁移。规则／检查器已有独立提交，不能把当前HEAD当成全部运行时工作树已验收的证明。

## 代码分层与当前入口定位

[分层与证据地图](engine-layer-map.md)集中区分MT Framework相关基础结构、MHXX映像内具体派生类型、3DS应用／平台接合层及PSV目标适配；逻辑职责不等于已证明的原始库或正式符号归属。登记核心与启动驱动的三个原函数体已原生还原，而`sFestaMain`与`sFestaApplet`的构造／工厂／step目前只有静态证据：`CF1298`是描述符虚表地址点，不是此前推测的通用工厂表；类型登记不证明实例创建或启动必经。规范启动链已核到`0x0010001C → 0x00127A64 → 0x00127E94(DTI 0x00D79AA0)`，该DTI类型名字节为`sFestaMain`（见地图2.3）；`sFestaApplet`是否属于该启动路径仍未证明。驱动之后又新增启动上下文构造控制流，但具体`sFestaMain`／`sFestaApplet`的构造体、工厂／step仍无原生实现，生产Vita入口与CG／菜单状态不因这些基础切片而改变。

## Git历史基线与保留WIP

本轮Git整理按既有`map-review-freeze-v4`的真实冻结字节补录此前已验收的目录／旧运行时基线，并记录早已批准且磁盘已缺失的旧路径删除；索引取冻结源码，不用当前服务候选冒充已验收版本。保留HEAD中较新的`check_artifacts.py`检查器，不从旧快照回退；源文件工作树不覆盖、不restore／stash。当前17份后续源码／测试分歧及新增服务候选、内存提取、UNITINFO等未验收工作仍留在工作树，不随该基线提交。旧`7d076cf7…`身份只绑定原验收快照，不能称整个当前HEAD或当前工作树均属于该源。此次不重跑构建、不恢复解释器开发、不生成游戏包；原生切片与分层文档仍是各自已提交工作项。精确索引来源、路径、盘面不变性及提交核对见本项`git-organize-*`证据。

## 当前路线调整与最新宿主证据

- 暂停继续扩展A32执行器及待补的349读取观察器组。现有代码、资源、用户debug、旧包、失败与实际副本全部保留；旧后端只作为历史／宿主对照参考。
- 新服务候选曾实际编译、链接、运行 **5407 checks，0 failures**，见 `evidence/runtime/srv-bootstrap-c-v1/service-349-formal-startup-v3/`。它是生成宿主夹具：含同会话349槽、受限分片比较、服务／对象与回复观测，不是原镜像、静态引擎或设备游戏运行。
- 当时分片比较仅有TLS全量与少量链字，不能称全BSS／栈比较。后补全可写区／账本等代码只通过 `service-349-coverage-syntax-v2` 的真实C11语法检查，尚未整体重跑，读取观察器组未实现；服务整项仍未验收、未提交，现暂停。
- 同一生产候选的六组旧门禁与最大JSON检查有通过记录；**没有该服务候选的新ARM／设备验收**。旧源码的ARM结果不外推到新工作树。5396／22失败、字段拼写编译失败、重复成员编译失败及校验器注释解析失败均原样保留。
- LSP仍有工程包含上下文缺口与超过5000行的测试覆盖限制；真实C11编译不是LSP-clean声明。仅具体C11关键字命名规则误报经独立判定，未泛化豁免类型／包含错误。
- 首个SDK静态原生切片已实现并通过以下有界验证；不依赖旧执行器，但生产绑定与游戏入口尚未接通。SDK胶水不算游戏引擎玩法已经完成，详见[当前计划](psv-port-plan.md)。

## 最新有界原生代码：回调、模式选择与启动标志

`application_hooks.[ch]`及应用链集成已完成：原生函数／参数槽按原偏移和存储序更新，默认登记已编译的`0x1008B0`模式选择器，14个槽复位而13／14槽保留；消息分派、字节访问、APT端口名纯锁存和两个C11原子写入均为直接C代码，不是解释器或原地址函数指针强转。`0x100800`只是转发，`0x1009A8`是事件泵，均不冒称游戏Main。

最终`hook-integration-build-v2`实际宿主3对象、ARM4对象及真实SDK可重定位链接通过，内核互斥量符号已解析，剩余限常规C运行库；无旧解释器符号。31条布局及4条原子断言保留。独立有界复核未见P1，两项P2已修：谓词之后重新读取三个回调槽，以及明确getter非空前置条件。主动5路径LSP仍有5项`sys/cdefs.h`包含上下文发现，不称LSP-clean，不改配置／头文件来消除显示。

原应用平台接口、模式表15项绑定、SVC23实际能力映射、线程事件泵／构造函数及引擎／资源仍未完整接通；缺绑定返回原生未完成且无原ABI结果，不假关句柄或报告成功。当前Vita入口仍链接旧解释器，没有执行新应用、ARM、原镜像或设备，没有新增测试工程或VPK，CG／菜单／GXM／音频与A1–A5仍未验收。

本项原作者曾尝试被禁止的`bash ls`，工具实际阻止、未执行；另对新C文件未经fresh备份／事前许可追加编辑。实际最终盘面与会话已保存，缺失中间盘面不重构、不追认许可，编译通过不抹掉过程偏差。详见[本项证据](evidence/static-native/engine-entry-chain-v1/)。

## 最新有界原生代码：类／类型描述符注册表核心

`src/recompiled/type_registry.[ch]`把原版注册`0x0083FD00–0x0083FE04`、名称哈希`0x0083FAF4–0x0083FB3C`与ID查表`0x0083FB44–0x0083FB78`还原为普通C。这是引擎侧类元数据基础，不是新增的SDK getter／wrapper：原生上下文自有构造前根（原`D84F6C`等价）与256个桶指针（原`D84F8C`等价）的零初始化存储，没有通用VA→指针、CPU寄存器数组或guest执行器。七个语义入参加上下文按`r0` this、`r1` name、`r2` parent、`r3` size与三个栈字（显式ID／flags／kind）保持。语义按原序落地：两阶段打包字写入、parent为NULL时改用自有根、兄弟与桶链分别追加、ID按完整32位查表、重复ID仍调名称比较但忽略其结果因此不去重；默认根不是伪类或工厂，子项可先于尚未注册的父登记，父构造后注册保留其子链。名称哈希CRC表`C84E6C` 256项与镜像逐位一致，多项式`EDB88320`、无最终异或；自动ID取种子`FFFFFFFF`与`7FFFFFFF`，非零显式ID（含`FFFFFFFF`）原样保留。所有源地址仅为identity／溯源，不转成函数指针。边界：官方类／符号名`MTDTI`未证明，不冒称；`0x0083FB80`排序仅捕获PARTIAL；未实现工厂／虚拟对象创建、描述符注销或锁。原生簿记状态不是3DS Result，构造阶段前存储零初始化，阶段中途的init直接拒绝而不是丢链重来。名称比较helper与原`0x002E8738`在字节路径按差值一致，原对齐字路径是缩放／饱和量值，二者不同；当前构造器忽略该返回值，因此eq／sign与已观测核心行为保持，但该helper不是`0x002E8738`全对齐的通用raw ABI替换，也不称四个原ABI函数已还原。

父正式`type-registry-build-v1`六项全部退出0：宿主对象、宿主smoke链接、宿主smoke运行、ARM对象、ARM REL与ARM符号；两侧均为gcc C11 `-O2 -Wall -Wextra -Werror`加既有授权包含覆盖。构建目录`build/static-native/type-registry-v1/`，原始材料`evidence/static-native/engine-entry-chain-v1/type-registry-build-v1/`（含`stdout.bin`、`build-report.json`、`source-manifest.json`、`fixture-reference.json`与`arm-symbols.stdout.bin`）。实际执行过的只有受控原生宿主元数据夹具：真实注册后查表命中、子先于已初始化但未注册的父、两阶段打包字段终值、兄弟／桶追加与重复ID首次命中、显式`FFFFFFFF`、以静态原表为golden的哈希、空名种子、本节点`first_child`保留，以及父子表为空分支中已有非空`next_sibling`不被清除、以及中途init拒绝。**未执行原镜像、ARM、游戏、Vita3K或设备**，未新增测试框架／生产测试套件／Makefile／VPK。ARM REL导出8个符号，未解析项仅标准C `memset`，无旧执行器或其他内核依赖；本项不需要那四个内核互斥量函数，不沿用旧回调链的链接结论。

源码审查在首份正式构建前发现并修正一处真实缺陷：首稿漏写空桶头，已按原`0x0083FDC8`在状态写入与返回之前补`*bucket_slot = self`；错误首稿（含误写的结构尺寸断言与游离断言）只以实际preimage保留，本模块没有正式失败的构建或smoke输出，不把它写成编译或测试失败。LP64原生56B与ARM 32B布局断言以原始C11 `_Static_assert`保留，未加lint包装。两份新文件的主动LSP探针对`sys/cdefs.h`有2项包含上下文发现，而真实宿主与ARM编译器通过；不称LSP-clean，不改`.clangd`／SDK，也不以sysroot缺口当作或否定代码干净的证明。既有原生应用／生命周期／回调钩子、真实`SceLwMutex`与源码SDK范围未变，旧WIP未动。验收路径审计另发现修复代理请求被禁的`bash ls`查看备份目录，工具明确阻止、未执行；首次`type-registry-acceptance-v1`因严格禁止尝试的断言停止，未暂存／提交。原始请求、拦截结果与失败审计均保留在本项证据中，不能把六项构建通过称为流程无偏差；新范围审计单独记录此已阻止尝试，不重跑构建。本项按独立工作项验收与提交，不夹带其他路径；1783项构造表、引擎Main、模块／资源、当前Vita入口与CG／菜单／GXM／音频及五场景仍未完成，不给百分比或工期。

## 最新有界原生代码：启动驱动的三个原函数体

`src/recompiled/boot_driver.[ch]`把`0x00127F84`运行字复位、`0x00127E94`创建并存储、`0x00127EC8`运行循环三个完整原函数体还原为普通C，公开`mhxx_boot_reset_runtime / mhxx_boot_create / mhxx_boot_run`。用的是普通C类型化自有指针与借用的逻辑帧／运行期视图，不搬原`0x2480`字节ABI记录blob，也不做源VA、虚表、地址分派、JIT或CPU数组强转；源地址仅作溯源。复位只读一次`D3EF98`并始终写`D3EDBC`，仅当非零才同时清`+0x14`与`+0x18`（`D3EDC0`）：源字为0时`+0x18`保持不动，第三个字仍从不被清；函数返回的是原函数自己的数据0而不是伪造的Result 0，原生能力状态另行分开报告。创建严格保持原序：复位→precreate（状态必须COMPLETE）→同一类型化DTI描述符的工厂→存入所提供的对象；后置依赖缺失不回滚已做的复位／precreate，工厂默认零回复不构成结果也不覆盖旧实例，而合法的COMPLETE＋`has_result=1`＋对象NULL是真实分配失败、写入NULL仍可正常完成创建，三者都不是桩。运行循环入口置`running=1`且从不清零，每轮重新读取帧内实例、退出字节（类`+0x54`）与当前step；step可以换掉对象或安装新的退出回调，并在下轮被看到。任一非零u8退出量先按谓词之后取可选退出回调、存在则调用，然后才写源退出字`D3EDFC = 0x7FFFFFFF`；原生失败、缺step或缺退出回调都不盖退出章而`running`保持1，NULL实例是显式原生域外而不是伪成功或编造的3DS错误。驱动本身不创建任何原版类。缺失必需的`0x0012B044` precreate、原生工厂、step或“字已存在但无原生函数”的退出回调一律返回默认`INCOMPLETE`(0)；源码里可选退出字ABSENT与PRESENT不同，源函数是void、R0被忽略，这与原生能力状态分开。调用方必须已经正确原生构造上下文并保证生命周期；本项不声称`127A64`整个入口或`12ADC0`终结器已还原；`127F24 / 12ACD8`构造控制流由下一节单独还原，不等于具体`sFestaMain`构造。也没有假ready setter、fakeMain、必需子对象置NULL、`request_quit`或指令预算。

父正式`native-boot-driver-build-v1`八项全部退出0：宿主类型、宿主启动、宿主smoke链接、宿主smoke运行、ARM类型、ARM启动、ARM REL与ARM符号；两侧均为gcc C11 `-O2 -Wall -Wextra -Werror`加既有授权包含覆盖，新驱动与既有`type_registry`同批编译并链接。构建目录`build/static-native/boot-driver-v1/`，原始材料`evidence/static-native/engine-entry-chain-v1/native-boot-driver-build-v1/`。ARM REL导出11个公共符号（3个新驱动＋8个既有注册表），未解析项仅标准C `memset`，这两个组件不依赖取指器、CPU／guest map、SVC或内核接口。实际执行过的只有受控原生宿主夹具：其注册表登记的是合成夹具描述符，工厂／step／退出回调都是控制夹具而不是还原后的游戏实现，实测覆盖复位不对称、precreate失败阻断工厂、默认零回复不当作NULL成功、UNSUPPORTED保持、合法的NULL工厂写入、run在NULL／缺step／step未完成时不盖退出章、回调同时换`context.instance`并安装新退出回调后下一轮以另一对象退出255、必需退出缺失或未完成不盖章、可选退出缺席直接跳过。**未执行原镜像、ARM、游戏、Vita3K或设备**，未新增测试框架／仓库测试文件／Makefile／VPK，只有专属构建目录内的受控夹具。源码类`Festa`的原生工厂、构造与step仍未实现。

头文件初稿的`mhxx_boot_precreate_fn`未定义与precreate失败传播写成void是真实审查缺陷，在首次正式编译前经fresh备份与许可修正，工厂的原生错误检查次序也同期纠正，因此本项没有正式失败的构建或smoke输出。两份新文件的主动LSP对`sys/cdefs.h`有2项包含上下文发现，而宿主与ARM真实编译器均通过；不称LSP-clean，不改`.clangd`／SDK，9条C11 `_Static_assert`原样保留。既有SDK／应用／钩子代码未变，26条SRV／UNITINFO WIP未动、未验收。本项是需要的引擎启动基础设施，不是可玩引擎或完整游戏Main：1783项构造驱动、真实上下文所需平台能力＋运行期precreate、`sFestaMain`的多个子对象派发、工厂／step／析构与GXM／CG音频／菜单／村庄均未原生实现；不给百分比或工期。下一主体项按实际上下文构造、运行期precreate与真实`sFestaMain`模块／资源集成推进，不转向测试或报告扩张，也不在未证明前走`sFestaApplet`备选路径。过程偏差见§7。

## 最新有界原生代码：启动上下文构造控制流与原生查询

`src/recompiled/boot_context.[ch]`新增，`application.[ch]`／`application_internal.h`相应调整：把`0x0012ACD8`构造、`0x0012C154`基构造／`0x0012C12C`全局关闭接口、`0x00127F24` prepare包装与已知getter落为普通C。marker用显式`uint32_t`常量0/1/2，源虚表VA只在注释；帧用类型化字段和256个真实原生指针槽（原`+0x14..+0x413`，计数`+0x414`不是`+0x2414`），不搬`0x2480`字节源记录，不做地址分派／vptr强转。基构造只做C11原子初始化word1／owner0／count0与byte0，不创建OS互斥量、`SceMutex`、递归锁或wait；`12BD50/12CDB8`按原`BX LR`落为真void no-op。

构造按原序：基初始化→上下文marker→全局关闭接口→实例NULL／早发布`D3EF94`→flags`2424/25/26=0/1/0`→计数`0414=0`与256槽清空→`D3EF98/9C`→exit`2448` ABSENT→`12BA10`→8项必需能力`12B828/12B9BC/12C02C(16,16)/12BAC4(+负错误`2E3DC8`)/2FF39A/100218(+负错误`2E3DC8`)/100194`→`1001B0/304EF4/1001FC/1001D4`→mode30→`100C40`→THIS。缺后续依赖不撤销先前写入，没有全依赖预检或回滚；prepare仅构造实际完成后才写PREPARED并发布`D308B0`。`12BA10/30B604`是普通load／check／store而非CAS，启动调用方须串行化；粘滞失败保留guard=1但不把BSS 0伪装成完成。

应用头新增`mhxx_app_query_request`：`payload`是真实原生指针，请求按原生对象的`sizeof`分配而非20字节源包，`size`字段仍按原式`length * 16 + 12`计算，`reply_word_valid`／`payload_bytes_written`是native-only尾部并在传输前置INVALID。`2E3C44/2E3C4C/2E3CCC`不再是回调，已知getter直接走原生查询；`1017E0`在帧设置与请求写入后从独立的`D3FA8C`字加载，不是`D403A4`平台字。非负RC缺回复或不足1／4／28字节在`2E3F38`返回INCOMPLETE且has_result=0，不补默认字节；合法负RC仍has_result=1且允许无payload。`1001B0`以只读`C90990`的`FFFFFFFF`起算并返回更新后byte3，`1001FC`查询1B，`1001D4`查询28B临时但只复制24B到`2430..2447`，exit`2448`分开；`100B7C`跨重启保存原生输出指针，`1012BC`查询后经close_runtime返回原查询RC而非close结果。`100F98`保留负R0与MOV-PC参数（`1001C8/1001EA/10020C`），不做PC执行。

父正式证据：`native-boot-context-compile-v1`首阶段因注释中的嵌套注释记号触发`-Werror=comment`失败；`compile-v2`宿主7 TU通过后ARM因短枚举违反4字节marker断言失败。改为显式`uint32_t`存储、保留断言且不改配置后，`compile-v3`与`smoke-v2`通过；随后修正三个getter未向构造结果传播查询失败定位的问题，最终`native-boot-context-compile-v4`的宿主7＋ARM8＋SDK REL＋符号共17阶段全退出0，ARM REL仅未解析标准C`free/malloc/memset`。`smoke-v1`另有父夹具回调签名编译错误、未执行，原稿与修复备份均保留；最终`native-boot-context-smoke-v3`链接及受控宿主运行均退出0，核对原生指针、独立服务字晚加载、`FFFFFFFF`初值／byte3、1B／28B查询与24B拷贝、构造／prepare顺序、缺失能力的部分状态与粘滞失败、真实输出有效性及三个getter失败的`2E3F38`定位均传到构造／prepare，且不发布PREPARED或执行后续mode／拷贝。8项平台能力仅由合成夹具提供；两个错误报告未安装、未执行，不冒称已覆盖负结果报告路径。未执行原镜像、ARM应用、游戏、Vita3K或设备；最终主动LSP仍报告13项：5项`sys/cdefs.h`包含错误，以及8项声明／类型诊断；均未抑制或直接判作误报，不称LSP-clean。真实GCC、SDK链接与宿主夹具按各自独立证据记录。

构造控制流已原生；所需真实平台能力与具体游戏对象仍未实现：8项必需平台能力与2个错误报告未恢复，`127A64`整入口、具体`sFestaMain`构造／工厂／step／析构、多个子对象派发、1783项构造驱动、GXM／CG／音频／菜单、原生资源接入与可玩VPK均未完成，当前Vita入口仍链接旧解释器；没有百分比、工期或新可玩包。

## 最新有界原生代码：Job worker三前置

`src/recompiled/job_worker.[ch]`新增，把`sFesta`工作线程所需的三段完整原函数体落为普通C：`88052C` worker状态构造、`12C53C`栈子对象构造与`12C4F0`栈分配。公开`mhxx_job_worker_construct`／`mhxx_job_stack_construct`只返回原生初始化状态，不伪造源Rc或源R0；源`880570`以`MOV r0,r5`返回输入worker（源THIS），原生调用方仍持有该指针。C11类型化线程／事件引用初值为ABSENT NULL，不是活句柄0；栈data为NULL、源size为0、原生所有权元数据为0。构造只写已证字段，`+05..+0B`、`+1C..+2B`等源未写字段保持原样，不做整对象memset；原生物理`sizeof(mhxx_job_worker)`不是`0x44`，也没有该尺寸断言。源`88055C`的预索引`STR!`把指针从stack`2C`推进到worker`38`，先写`38=0`、`40=FFFFFFFF`、`3C=0`，再由`2E6034`/`12DA80`内联把`38`置1、`3C/40`清零，无`44`写。原生用C11 `atomic_init(0)`后relaxed store 1并按源顺序清零两字；这是自有原子初始化，不是OS互斥量、ready标志或CAS锁，也不创建线程／事件。

栈分配按源u32取模：`expanded=(((request+FFF) mod 2^32)&FFFFF000)+1000 mod 2^32`，`4000→5000`（16KiB请求扩为20KiB），对齐固定`1000`（4096），不是worker尺寸；没有已证明的guard page，只是公式多出的4096。分配前先把展开尺寸写到stack`+8`，然后读LIVE固定表槽5=`[D858FC+14]`，ALLOC方法`+20`，无typeID／DTI选择器，也不是bootJob`+24`。该槽是本项真正未还原的引擎分配器叶子，不是平台SVC，也没有生产堆／默认malloc；缺槽／ops／allocate时保留已写尺寸并返回INCOMPLETE/has0，不伪造ready、成功或回滚。分配回复所有字段即使失败／has0也定义，先查status／has，保留实际非COMPLETE状态与pending所有权，不自动释放旧指针或pending。源COMPLETE/has1/NULL存NULL并给provided BOOL0，是正常完成的分配失败，不是INCOMPLETE（与Job`8358DC`的NULL解引用相反）；非NULL且所有权、容量、4096对齐充分才存指针并给BOOL1。缺回执／未定义／物理存储无效返回INCOMPLETE/has0，绝不伪造BOOL0/1；u32回绕展开为0仍调用provider，不钳制／拒绝。释放体未恢复，调用方按API所有权契约显式保留旧token。

父正式`job-worker-compile-v1`四项全0：变更TU宿主、ARM、SDK REL与nm；既有8/9模块经源码／产物SHA核对后复用，45份源码／WIP不变量未变。C11断言保留，未改SDK flags／`.clangd`／头；组合REL仅标准C`free/malloc/memcpy/memset`未解析。`job-worker-smoke-v1`宿主链接与受控运行均0、550项PASS，仅用合成宿主`aligned_alloc/free`；无大尺寸回绕分配、线程／事件／内核／原ARM／游戏／设备执行。覆盖构造ABSENT引用、未触碰字段、原子`38/3C/40`、槽5先写尺寸、回绕0仍调用、NULL正常BOOL0、失败／待处理所有权、真实物理对齐／短容量／所有权失败、固定槽重载与不自动释放；写入顺序仅有静态源证明，没有运行观测。

过程：首个作者两次初始写入受父前次GO误导，原子`3C/40/44`与多余`038`字语义错误；父前次GO中的错误`atomic 0`表述与“无THIS”备注也保留为历史。父在首次正式编译前依据`88055C`写回与`880570` THIS证据，以两次fresh GO组合编辑（每文件一次）修正，故本批没有正式编译失败。初始会话／原像在`job-worker-atomic-preimage-v1`，修复会话绑定`job-worker-compile-v1`（30bf…），夹具单写9de1…且无shell。子代理曾请求LSP改写或宣告误报，父均拒绝；保留断言、前两稿与真实四项零编译。当前主动LSP仅`job_worker.h:78`／`job_worker.c:7`两项`sys/cdefs.h`包含错误，不抑制、不改配置、不称LSP-clean；先前“保留命名”提示不作删断言依据；047的流程违规不因本项通过而抹掉。父核基线`241bd1a`，最终独立提交绑定由`job-worker-commit-v1/commit-report.json`记录，不自造hash。

关键依赖：此前两个scout称`8815A0`计数0／两循环为空是错的；`881FF8`在`882098`置`1C0=1`、`882140`读R1且到`882190`调用前无写，故`8815A0`真实R1=1要求1个worker、16KiB请求扩为20KiB栈、事件、`12C74C`线程创建与真实入口。不得清零计数／跳过必需NULL或伪造worker ready。剩余`12C74C`／事件／worker入口、调度器与时钟原生绑定、完整`881FF8`及具体`1CC4DC/1CBDA4`仍缺；下一步是真正worker创建／编译入口，不是更多getter包装。`623AE4`频率`268111856`与有符号`BE5088`数学已有静态捕获，但时钟System单位／epoch绑定未验证、未实现，未知即INCOMPLETE，不伪造时钟或UID，也没有源ThreadHandle→SceUID强转。生产Vita入口仍链接旧解释器，无新VPK／可玩／菜单／GXM／CG／音频／五场景验收；原版CG→可操作原版菜单＋音频仍是下一正常实机节点，无百分比／工期，资源根仍`ux0:/data/mhxx/data`。

## 最新有界原生代码：worker同步与任务派发

`worker_sync.[ch]`／`worker_dispatch.[ch]`新增，`job_worker.[ch]`修改：worker事件字段从内核句柄指针改为两个32位原子字——状态位＋gate；guard用gate，owner为原子原生指针，depth为原子u32，只用分离load／store、无复合RMW。owner是C11 `_Thread_local`标记地址、按线程逻辑归属，不是Svc 37 ID或伪造0，初值1／NULL／0；线程字节`005`、停止字节`028`构造仍未写出，`020`／`024`与停止字上半未触碰，`8815A0`以后才初始化且未移植；原生`sizeof`不是`0x44`，有用C11指针／布局断言按真实次序与类型保留。既有worker／栈三段体语义不变（源NULL栈为正常BOOL0），固定分配器槽5的`+20`方法未改，仍不涉及DTI选择器。

gate快路径正v→−v CAS，慢路径登记负`v−1`后等待，唤醒`1−v`，释放取负后按有符号`>1`唤醒一；无硬计数预算，gate 0按源自旋、不假yield。guard的TLS读两次、第二次owner前有gate，depth 32位回绕，无owner校验／清理。flag1粘滞−2清／1置，flag0一次性−1清／0置。WAIT`2E5AD8`：−2等一次即返回不重查，−1等待重读，0 CAS消费−1，1立即，其他等待重读；SIGNAL`12D9C8`：−1存0唤醒1，−2加gate锁存1唤醒全部再释放；CLEAR`12EEB0`：1加gate锁存−2再释放，0非CAS存−1。SVC22的kernel R0忽略、回调只报原生状态；worker等待按ALL阈值0（不是未用−1变体）、wake 1或−1全部、timeout 0不是真实时钟。provider未绑定在既有写入后按阻塞VA返回INCOMPLETE，保留guard、不finally解锁／回滚／默认唤醒成功；真实Vita Wait/Wake本批未实现，这是未还原平台叶子。

派发：不可变编译绑定＋真实原生接收者＋raw32参数，不解码源MFP；`1CC218`是池指针`C51040`后接`{1CC4A0,0}`，先前内联Pair推断错误，raw参数`MOV 0`／`STR SP`是raw32零、未证明浮点；`1CC4A0`未绑定。raw成员调整量不作原生字节偏移。OwnerBase＋ConcreteVT＋`44`都直入`8808D0`；当前owner是`[D3EDB8]`单字段而非`*D3EDA8`，写者`88205C`已证；`count<=1`／N4重叠推断否定。生产`880A44`先self→自增2字64计数→存binding／参数，u64回绕无atomic64；消费前自增、再选EmbeddedPending；binding快照→invoke前清除→重载self／参数→SUCCESS／ABSENT后无条件self NULL；缺函数或未完成callee在consumed＋＋／clear后INCOMPLETE has0保留self，不伪造0。guard全局`D3EDA4`与owner 10 flags独立重载保持源不平衡；内层排空不再多等TaskA，相等SIGNAL DONE再查Stop，源仅真实Stop返回0。入口先guard再直接当前ownerSlot调`8808D0`，无stop setter，`12C74C/8815A0`未做。

内存模型：原捕获无DMB，原生用C11 acquire／release与原子指针／32位字对避免多核UB；保留分离load／store与源次序，普通store不额外加锁／CAS、不作racefix；计数对是原生两字而非宿主64位原子。这是原生次序适配，不是原ARM屏障事实。

证据：独立`d0e23fd2`复核无保真缺陷，仅P2诊断`880AA0`离开／`880A64`进入不符并在夹具前修正。`worker-sync-dispatch-compile-v2`全部10项0（宿主3＋ARM3＋SDK REL/nm＋真实SDK pthread REL/nm），旧对象SHA核对复用。C11 TLS：真实SDK libgcc emutls基线有8个weak pthread未解析，父强制真实SDK libpthread与正常`SceLibKernel`／`SceKernelThreadMgr`桩（非假TLS／defsym）后8项强符号解析；`vitasdk_get_tls_data/vitasdk_get_pthread_data/vitasdk_delete_thread_reent`及`exidx_start/end`等仍部分未定义，不是最终ELF、未验证逐线程Vita TLS运行，不能写成只剩4个标准C或TLS已接受。`runtime-link-v1`错误`-lSceKernel_stub`失败、v2正确SDK桩0通过，raw保留；源算法未为链接改动。C11断言全保留，无SDK／头／`.clangd`／告警抑制。`worker-sync-dispatch-smoke-v2`宿主链接／运行0、`PASS worker-sync-dispatch-smoke-v1 (165 checks)`（输入标签v1、实际证据v2），只有脚本化合成宿主仲裁者，无真实内核等待／线程／事件／PSV／原ARM／游戏；覆盖构造角色与未改字段、guard递归、gate快慢路径与槽重载及失败部分态、事件四态、手动ONE返回、clear、signal缺唤醒保留gate、发布回绕、INNER pub5cons1一次回调不多等WaitA、present缺函数／Unsupported消费清binding保留self、入口晚owner与DONE先于stop、条件leave独立重载；store次序仅静态证明，无真CAS竞争／伪唤醒证明，宿主回调Stop数据非生产quitsetter，无性能／百分比。

过程：首个作者实际执行一次被禁`bash ls`（`E`，`compile-v1/actual-author-session`）；头文件8 hunk仅7应用，部分态在`worker-sync-dispatch-partial-header-preimage-v1`，fresh GO后第二次只改三个原子void指针断言类型与过期构造注释，无回滚；夹具作者`41d`在初写后未授权再编辑、无fresh备份／GO，mtime未知，不追认；严格`smoke-v1`因4处真实CEnv类型混淆失败且未执行，fresh 459行备份后一次编辑4处`2c737`、v2才165。实际首写工具内容（非文件系统preimage）保留compile-v2，不重构历史。P2宏修复H／C各一次；`static-capture-v1`的SyntaxError／else None与`task-binding-v1`把POOL当Pair的TEXT外断言保留，v2证明间接。26条WIP未验收、45不变量未变、索引空。主动LSP 6项`sys/cdefs.h`（`job_worker.h:81`／`c:7`、`worker_sync.h:57`／`c:8`、`worker_dispatch.h:64`／`c:7`），不抑制、不称LSP-clean，审查者旧`sourceSyscdefs`不作验收依据。

限制：无真实Vita Wait/Wake后端、真内核Arbiter、线程创建／启动、`1CC4A0`、完整`881FF8`、具体Main`1CC4DC/1CBDA4`、1783构造、GXM／CG／音频／菜单／存档／建角／村庄／原生Fs资源；生产入口仍旧解释器，无新VPK；下一正常实机仍是原版CG→可操作原版菜单＋音频，资源根不变；下一步真实Wait/Wake地址域绑定与真实worker创建／入口，不是更多getter。父核基线`5a32379`，最终提交绑定由`worker-sync-dispatch-commit-v1/commit-report.json`记录，不自造hash。

## 最新有界原生代码：Job／JobThread 有界原生簇

`src/recompiled/boot_job.[ch]`已把九个原函数体落为普通C：`8357F8`构造、`8358DC`分配并追加、`834DE4`包装、`835890`释放、`8358C4`身份复位、`12C4D4`选择器、`B15F50`默认初始化、`881598` owner读与`881414` owner写。`boot_context.h`只增加最小公共`mhxx_boot_child`类型化原生操作／release与环境，并修正编译器实际报出的文件作用域前置tag缺陷；没有把它扩成通用对象系统。描述符是56源字节的类型化记录而不是14个标量字：借用名称／owner、4个编译期成员绑定与3个尾部；子对象基类最小且类型化，上下文携带64个类型化分配器引用。原生DTI保留原打包位23..28并接收完整ID分配参数，id 0不被禁止。分配请求同时携带原版92字节／对齐16／完整ID与原生Job尺寸／原生对齐（≥16），不搬原记录blob、原始虚表或运行期分派。

默认`B15F50`在零环境与环境初始化后显式一次执行，一次性守卫先于写入；每个构造读取自有可变的默认记录，只读对是`C897A8`而非`D897A8`，空名数据在`D63601`。根记录调用点`881FF8`的member0由`881598`读、member2由`881414`写，member1／3不存在，tags为6／80，名称为`JobThread`；owner指向真实调用方`084/1C0`字段，setter先看容量、0→1、无符号最小值、>1钳为1、写`084`并保留owner身份，不造full Main。顺序按原版：修复后的构造为kind→key→flags，复位为member `0040`→words `50/54/58`→member `0048`；创建先检查计数；计数≥256时容量已满，直接返回COMPLETE／has1／NULL，不调用分配器。分配器提供的COMPLETE／has1／NULL则会在原`835944`解引用，因此这一分配失败路径才返回原生INCOMPLETE／has0；每份分配回复元数据即使失败／has0也定义，源Result单列，保留实际非COMPLETE状态与待处理的自有存储，不自动释放或回滚。构造与Kind／key在DESC之前，完整DESC实际完成后才做PRED拷贝检查（新调试点`835964`），flags更晚；回调后重载计数、槽写入前自增；包装写原始`0050=1`而不是浮点1.0。释放先重置操作、重载当前DTI／槽分配器，再按原生指针＋大小释放；释放后不读，也不自动减计数或移除槽。缺原生可调用成员／默认／释放时停在缺口，不伪造源3DS结果、成功或数据。

父正式证据：`boot-job-compile-v3/compile-report.json`共21阶段全部退出0（宿主8、ARM9、SDK REL/nm与真实SDK libgcc REL/nm），仅标准C`free/malloc/memcpy/memset`未解析；对齐取模的`__aeabi_uidivmod`由SDK libgcc解析，不是运行期CPU解码。`boot-job-smoke-v3`受控宿主链接与运行均退出0、537项PASS，但分配只用合成`aligned_alloc/free`，不是生产堆／线程／OS／游戏；`NativeTypeRegister`只创建合成夹具DTI，不是`DB0878`。覆盖owner／root／生命周期／容量／原生物理请求／完整ID／原生失败状态与待处理存储／默认与缺失可调用成员／PRED失败保留DESC／包装原值／计数重载／分配器重选／释放与ops复位／不移槽；计数在槽写入前自增只有静态证明而没有回调观测，DTI id 0与通用release桥未测。初次`compile-v1`宿主首阶段确实因缺文件作用域子tag失败，随后是不兼容回调指针与未使用构造局部；这些是真实GCC错误而不是LSP误报。`compile-v2`的19阶段通过后，父用原版`83594C/54/58/5C`完整DESC与`835964` PRED证明修正了DESC/PRED全依赖预检次序缺陷。`smoke-v1`父命令缺`-Isrc/recompiled`报header NOT FOUND、未执行；`smoke-v2`夹具用可变RTTI描述符而非Job描述符、未执行；两处声明类型修正后`smoke-v3`才537项通过。所有实际输出保留，不写成源码／编译器“17阶段全部首过”。

限制：没有生产分配器、OS线程、调度器、Main、GXM、音频、菜单或游戏验收；引擎分配器ALLOC/FREE叶子绑定仍未还原，不是直接平台SVC或“成功malloc”。生产Vita入口仍链接旧解释器，没有VPK构建、设备、原镜像、ARM或游戏执行。`CG→可操作原版菜单＋音频`仍是下一正常实机目标；`881FF8`、线程／时钟、JobThread及其所需Main／资源依赖、完整基类与`1CC4DC/1CBDA4`都未还原，不发停点包。`JobThread`名称与描述符已证明，但不表示线程在运行，也不以伪NULL补齐必需子对象。已有已验收的DTI排序依赖仍是源码`83FB80`，不因本批撤销。

## 最新有界原生代码：类型描述符树排序

`type_registry.[ch]`补齐完整`83FB80..83FC38`默认根排序与`83FC40..83FCFC`递归子树排序，公开`mhxx_type_registry_sort_default_root`。它按名称严格`>0`选择最小节点，重名保序，先断链挂尾、提交后再递归；只改可达树的`first_child/next_sibling`（包括默认根的`first_child`），不改桶链、父指针、名称、ID、打包字、标记或登记状态。尚未挂到默认根的父子树不被扫描。调用方保证有限无环、名称及指针有效、无并发访问；没有排序预算、分配、去重或地址分派。比较助手的符号／零值契约已足够此调用。

`type-tree-sort-build-v1`宿主／ARM变更单元编译、SDK REL与符号检查4项退出0，另7份既有ARM对象在源码／产物SHA核对后复用，未冒称重编；整批REL仍仅余`free/malloc/memset`。`type-tree-sort-smoke-v1`链接及受控宿主运行2项退出0，核对空树、空名／大小写／高位字节、重名稳定性、递归子孙、重复ID的桶顺序与查找不变、父先未登记／后登记、幂等性及无效上下文不写入。只执行小型原生宿主元数据夹具，无新仓库测试文件／框架／Makefile，无原镜像、ARM或设备运行；两个改动文件的主动LSP仍各报`sys/cdefs.h`包含错误，不称LSP-clean。

静态完整体确认`881FF8..882318`及其`882064 → 83FB80`依赖；该基类与具体`sFestaMain`、线程／时钟／JobThread／分配器仍未原生接通，不生成必停的半构造Main。作者另实际执行过本项禁止的一次只读`git rev-parse HEAD`，原始会话保存在`type-tree-sort-freeze-v1/`，不是已拦截请求，也没有Git写操作；26条旧WIP不动、不验收，不称流程无偏差。当前Vita入口、CG／菜单与既有平台缺口均不因此改变。

## 此前已验收：应用函数链、注册表与PSV同步

`src/recompiled/application.[ch]`／内部头恢复实际调用 `0x127B34 → 0x10004C` 的4个入口和21个helper；`startup_registry.[ch]`恢复 `0x12BB74` 环形注册表。`src/platform/vita/native_mutex.[ch]`提供真实SceKernel轻量互斥量与原生所有权／释放接口，启动默认调用注册表本体，不再依赖该处空绑定。共26个有界原函数；没有取指器、PC分派或旧解释器链接，不等于原生游戏已经启动。

最终 `native-integration-build-v2` 实际完成宿主2个对象、ARM3个对象及真实SDK可重定位链接，四个互斥量函数已解析，其余未解析项限常规C运行库。`-Werror`和22条应用布局断言保留。最终源／产物哈希、命令与实际退出码见[证据](evidence/static-native/startup-chain-v1/)。这是对象／REL产物，不是完整可执行程序；没有执行应用、ARM、原镜像或设备，没有新增测试套件或VPK。

修复包括计数0创建未持有互斥量、锁内读取表头、`0x100330`写正确的`service_word_014`、第八原始参数0、诊断第三符号位和连续五字表。最终`0x12C74C`仍收boot+0x0C及第五表字地址；父曾误提改为boot基址／标量，完整ASM复核在落盘前拒绝该错误方案。头文件部分应用的真实盘面与后续fresh修复均保留，未重构或掩盖。

DATA／BSS只按已核实的构造函数前种子初始化：platform+0x24为FFFFFF00，+0x04原值指向RO字符串`APT:A`而非Thumb代码，仍未重定位。该基线当时的33项函数边界已有部分由本轮回调／原子代码替换，不能沿用旧数量表示现状或完成度。1783项构造表、当前Vita入口原生替换、实际引擎／资源与五场景仍未完成；继续主体调用链，不扩大SDK包装器或测试工程。

主动LSP检查7个新源得到13项SDK／sysroot包含、类型及布局上下文发现；精确同源的真实目标编译通过，但**不称LSP-clean**，已记录覆盖限制，不改`.clangd`或全局头、不删断言。旧kernel头的8项编辑器上下文发现仍是独立历史限制，不是本模块依赖。

## 首个静态原生切片：两个SDK函数

源码为 `src/recompiled/svc_platform.[ch]`，独立测试为 `tests/recompiled/`，逐字溯源见[切片说明](../src/recompiled/README.md)。固定原始输入的19条指令＋2字面量已静态核对；普通C函数使用具名TLS／session状态和原生API边界，不含取指／解码、PC分派、CPU寄存器数组或guest_map逐指令访存。

| 门禁 | 本切片实际结果 | 证据 |
| --- | --- | --- |
| 独立C11编译／链接／受控宿主测试 | 187 checks，0 failures，child0；仅两个翻译单元 | `evidence/static-native/svc-platform-v1/formal-host-v3/` |
| VitaSDK对象／静态库／可重定位链接 | ARM REL通过，未解析符号0；未链接旧执行器／map／PI／内核模型；无直接3DS系统指令 | `evidence/static-native/svc-platform-v1/formal-arm-v2/` |
| 原字与实际宿主链接隔离 | 19＋2逐字一致，宿主／ARM无旧后端符号 | `evidence/static-native/svc-platform-v1/formal-provenance-link-v3/` |
| 独立Clang-C11语法 | 实现、头文件按C11及宿主测试均child0，不改配置 | `evidence/static-native/svc-platform-v1/formal-clang-v1/` |

保留Connect负transport下的无条件输出字存储；IPC先写10002／20，transport bit31清才取service Result。默认状态0是未完成，完整结果必须显式声明；缺绑定／未提供ABI输出返回独立原生拒绝状态，`has_result=0`，不是伪造3DS Result0。测试回调只提供受控ABI输入输出，**生产SM服务、句柄分配、线程TLS绑定与游戏入口尚未实现**。

输出仅为对象、静态库和可重定位文件，不是可执行VPK；未运行ARM、整份原镜像、模拟器或新设备测试。当前Vita应用仍链接旧解释器，不能据此称整款游戏已静态移植。LSP仍报告本机包含上下文缺口，真实编译与隔离Clang通过并不等于LSP-clean。

## 1. 用户下一实机节点与第一版

用户已明确：下一次正常上机请求以**原版CG→可操作原版菜单，含同步／菜单BGM／必要音效／GXM**为集成目标，不再每个bug或几条指令发包。TLS等小阶段只内部开发／验证；仅硬件专属阻断集中说明证据／目的后再测。菜单候选尚未产出，不预先称成功，也不取消原五场景第一版。

**没有可玩的第一版。** 原版CG／菜单／选档／建角／村庄全部未验收；GXM桥、CG音画同步／BGM／必要音效、完整资源／CRO／输入／存档尚未贯通。已有用户回传的实机底座日志，源绑定到927ff...420b1并到达0x12AAE4；无游戏画面／音频或Vita3K验收，生成／构建数不是完成度。

## 2. 历史解释后端已验证的限定启动路径

- 程序／SDK I/O接线、严格三文件启动资源验证、内存权限／knownness／epoch、BSS／构造函数／主栈和已覆盖A32路径。不是完整ARM／Thumb或游戏启动。
- 用户态SVC21的per-run typed AddressArbiter表、prepare→完整Result0／真实非0handle校验→commit。旧profile／API和四旧测试保留，原3DS SVC不直通Vita内核。内部close不等于guest CloseHandle／ArbitrateAddress／wait／signal完成。
- 真实四指令包装器执行LDR／STR／ADD／BX：handle1写outslot `0x0FFFFFE0`、SP由 `0x0FFFFFDC` 恢复 `0x0FFFFFE0`，PC由LR回 `0x12AAC4`。
- 新独立 `entry-a32-arbiter-caller` 执行五字AND／CMP／GE条件LDR-STR／POP。成功生成路径把活handle写入初始化DATA **`0x00D41058`（0→1）**，POP由真实saved LR返回 **`0x0012AAE4`**、SP恢复 **`0x0FFFFFF0`**；r3为真实known值，r4／r5按原opaque身份恢复，raw r15与PC仍分开。
- 原r3保存槽确被两次native STR当scratch覆盖：仅在真实wrapper收据、known活handle、唯一r3记录和epoch精确+2证明成立时，在私有事务视图中退休该失效记录，再调用不改body的严格POP。缺证明或任何后续槽失败均不发布CPU／inline账本／收据；r4／r5／PC保护不放松，成功不发布复制的HLE owner。
- SVC1槽、wrapper4槽、caller5槽分列；GE false仍各退1且不读未使用操作数，unknown N/V拒绝。五字后统一阶段停，重复step即使PC为旧已支持地址也0槽不fetch。
- caller／wrapper专用收据仅host witness，**没有设备JSON专用字段或设备执行证明**。生产JSON仍原schema／6144上限，不伪造目标机观察。

## 3. 最近已验收的旧map基线（历史内部结果）

本节仅描述源7d076阶段接受时的事实，不把其中“零生产调用者／未接服务”当作当前未验收工作树的现状；新服务候选及路线调整见文首。旧map阶段接受为 `docs/evidence/runtime/srv-bootstrap-c-v1/map-accepted-result-v1.md`，源7d076cf7c0f994b0d09ea80ddbaaa7763343237e7bb05deab69e2e79da9dbb33。原生成297停点不变，API目前生产零调用者，未实现端口／SM／虚拟PID。资源根仍ux0:/data/mhxx/data，日志父目录不动。全部门在新独占目录执行；旧用户实机结果不绑定此新源。

| 门禁 | 实际结果 | 目录 |
| --- | --- | --- |
| 持续A32旧覆盖＋map回包／union／ledger／来源unit | 3610 checks，0 failures，child0（旧3359覆盖保留，原链仍297） | `map-formal-startup-v3` |
| 主线程TLS | 288 checks，0 failures，child0 | `map-formal-tls-v1` |
| caller／条件／原子POP／生命周期／拒绝 | 736 checks，0 failures，child0 | `map-formal-caller-v1` |
| wrapper | 388 checks，0 failures，child0 | `map-formal-wrapper-v1` |
| 创建服务／事务／报告 | 519 checks，0 failures，child0 | `map-formal-kernel-v1` |
| 真实C最大结构JSON标准解析 | 通过，child0 | `map-formal-json-v1` |
| source identity敏感性／fail-closed | 12 unittest／OK，child0 | `map-formal-source-identity-v1` |
| 根host-test＋默认新根断言 | 675 checks，0 failures，child0 | `map-formal-portable-v1` |
| prefix拒绝路径 | 138 checks，0 failures，child0 | `map-formal-prefix-v1` |
| 真ARM编译／链接／SELF／SFO／VPK及产物 | 34 checks，0 failures，child0 | `map-formal-arm-v1` |

父后核67文件冻结未变，独立重算生产source_sha匹配。完整DATA／BSS／STACK raw＋known＋epoch、CPU与provenance账本拒绝原子、真实handle lookup均在生成用例覆盖。32位registry fingerprint只是逻辑字段观测，不是无碰撞全字节证明。

生产C最大结构报告5313B、含NUL5314B，6144容量余830B；父完整UTF8/json.loads核8records／64容量／uint32高计数／rbuf。它是容量夹具，不是原程序事件捕获。

## 4. 最近已用的底座检查点（非下一用户交付）

**不是用户要求的第一版游戏交付。**

- `build/psv-runtime/data-root-arm-parent-v1/mhxx-runtime.vpk`
- **96,366B**；SHA-256 `76623850eda11f9a05ae815f1d36e81bc3fa378864b3b023a42c863ede5e4952`
- source_sha `927ff6969695f59f7ad69abed951b745fa1549db27d64b0e4dd92cdb04b420b1`
- 成员仅 `eboot.bin`、`sce_sys/param.sfo`，没有游戏资源。ELF包含新根且不含旧根，日志路径未变；旧96369B包仍保留，勿与新布局混用。

用户已自行实机运行并回传debug两文件，父保存实际字节／SHA且不改原件。日志及JSON source_sha与本包927ff...420b1一致，真实三输入SHA通过，SVC21提交handle1/live1，351310槽／117101写、ARM PC12AAE4/SP0FFFFFF0，按caller阶段边界exit2。分类为用户回传实机日志源绑定，不是独立视频取证或五场景验收。父没有执行新C／Unicorn／Vita3K／部署；历史构造函数对照仍只绑定其旧源。

实机JSON的data_word=0是上次LDR缓存，非结束时live读；BSS known117081/117081但complete0源于状态门控。两者不证明写失败，也不足以直接观测实机global1。新源报告已改为当前map读值、按known覆盖报告BSS并拆分长行，生成回归已通过；不改旧debug，也不把生成global1冒称新的设备读回。原始证据 `device-arbiter-caller-v1/`。

## 5. 本轮真实资源整理（文件级验证，不是运行）

资源独立目录 `build/vita-deploy/arbiter-caller-data-root-v1/data/mhxx/data/`，三启动文件置根，完整RomFS保留原结构于romfs/，共13765资源。固定SHA、13762文件／2301600166B的源TSV路径大小、全部源→副本SHA均通过，原件不动。

当前纯资源完整ZIP2174400664B／快速三文件ZIP6296494B，CRC通过且都不含VPK。程序单独96366B VPK；先前把独立VPK并列放入传输ZIP的历史产物保留但不作当前交付，游戏资源从未进入VPK。当前只读根三文件，romfs/未挂载，没有本轮IVFC／guest／设备验收。[复制与日志回传](vita-smoke-test.md)。

## 6. 历史解释后端内部工作（不再作为当前路线）

以下保留各阶段当时的源码、局限及下一阻断记录，不能当成静态原生待办，也不把当时“尚未接服务”误作当前工作树事实。实际当前任务仅以[计划](psv-port-plan.md)为准。

TLS已内部接受：新288／0，旧675／736／388／514／138以及ARM34均在冻结新源重新运行零失败；生产JSON5313B完整解析。source=f38727761fa36b26889eacae1676d081cd3f75188cdd91012b62476c648e9d04，内部VPK100826B、SHA edc5148b521f20a1ad2c035ab67cdcbd8f4898aebc0f958dfa45360b7495f520，仅程序／SFO，不交用户、不替换已测包。55文件freeze与真实门禁见[内部接受](evidence/runtime/main-thread-tls-v1/accepted-result-v4.md)。

用户实机旧源仍只绑定**12AAE4**；新生成路径通过真实TLS五字至**12AAE8**（351315槽／117102写）：session-owned512B/C7/known0，MRC取已映射基址，不执行Vita CP15，真实STR到D3F578、BX真实LR。新源没有原镜像／Vita3K／实机执行，不继承旧实机结果。

**此前持续core底座已内部接受**：有限A32按known Exec Text解码，不再逐PC添pin／每helper硬停；旧profiles仍保留。新启动模式真实拥有BSS word epoch与TLS；LDREX/STREX按owner、backing、epoch数组身份和版本匹配才真正store，失配返回架构失败，不假成功。16ledger／8records／6144／65536／旧3M限制不扩。合成原池锁链44词／17store、另址11词与1/3/7分片通过；累计351359槽／117119写，UDF仅fixture哨兵，不把它说原码停止点。未支持Thumb/VFP算术/其他CP15/多数SVC，无新原镜像或device。

**当前QueryMemory已内部接受**：input仅R2，完整6reg契约＋revalidate通过才真commit，五输出由原wrapper真STR落地；成功仅清预约binding而保owner，条件Svc不强制AL，真实CPU precommit guard与HANDLED/FAIL_CLOSED记录分开。软件内核明示拥有[0E000000,10000000)子域：actual stack Locked/RW；下方Free需无任何已注册／declared重叠才登记，不是未映射随便判Free、不是旧Python gap或实机捕获。原SP移动只退休释放槽，12轮wrapper不溢16，ring固定最近8；N/A handle输出null，不改6144或删字段。完整原query/pool合成链99词，输出在frame重用前观测，最终pool状态真实。

**原TLS内容／窄byte／guest FPSCR已内部接受**：泛PC TPIDRUR0匹配init pin/map真实descriptor，Rt13经SP preflight而不是写入TLS地址；真条件不二次强制AL。mainTLS fine-mask逐byte跟踪、同值byte写也更新word epoch，饱和先拒不wrap；旧profile NULL语义不变，BSS/STACK仍word-only，非full byte VM。VMSR仅known源03000000写guest raw/known状态，不碰Vita FPSCR、无FP算术/VMRS。原49词TLS初始化独立生成段49槽／29真store／24whole known；6C仅1byte0已知，余3byte保持C7未知；其它未写区不补零，条件/owner/SP/epoch/隔离/切片均验。此阶段49与Query142各自验证；随后真实同session216组合见下，不把生成链冒称原镜像执行。

**单栈别名／Svc2B／同session216已内部接受**：原single PUSH/POP按字段ANYPC走同一frame事务，保opaque/epoch/PC←savedLR；PUSH收LR14拒SP/PC，未实现SP写回先拒；全PUSH每槽epoch可推进先于任何store。Process对象来自已校验exheader与实际map/stack，伪句柄非普通handle/PID；init seed及真实plan在precommit核当前binding/owner/完整policy。type20只回3reg、lowF0000000/high0、Svc0store，由wrapper2STR/caller1STR真写D612DC。声明release22E为兼容策略不是实机firmware；转换属性不注册猜测linear区间/大小/backing，不扩Query域。新组合43+99+49+25=216同session，无阶段间setPC；1/3/7按剩余216封顶，PC回真实savedLR而LR保12BA98。完整通过及独立审查见当前接受。

**已知整字byte／RSB／同session297已内部接受**：BSS/STACK跟踪仍word粒度，但原整字known1且源known时可STRB，其他3byte不变、epoch每真写+1；unknown-word无fine仍拒，mainTLS部分fine规则不变。DBB014的known0值来自之前实际117081个原清零store，不是calloc。通用RSB为operand2−Rn，S0/S1正确反序C/V；整字store写前采知识、成功后记账，修真实cached stack count漏增而不在失败时改counter。真实两次13词init与22词uncontended锁都执行，216+81=297槽，新增29store，停Svc2D前；下一fetch诚实unsupported0，没有fake port handle。原字106项静态逐项一致；6个false含两次callee BNE。1/3/7已列比较字段一致，CPSR/epoch全数组未纳slice comparator，epoch仅定点覆盖，不冒称全字节等价。

**原子8B回包map API已内部接受，但尚未接服务**：显式kernel byte来源网格，guest fine/coarse不被内核伪标；读取／word／byte／span用实际union。const map＋独立owned mutable ledger，真实map/owner/lifetime、外部trusted intent核计划VA/两值，两个epoch与三计数余额首写前全检；第二epoch饱和无半写，receipt核完整backing身份。FFFFFFFF payload合法，未知与epoch溢出另判；guest覆盖清失效来源。独立Qwen无P1后补already-guest-known保持／wrap测试，实际3610／0。仅直接API生成unit，不是原SM producer／handler执行；生产网格、PIDrealm、endpoint与SvC2D/32仍未接入，旧coarse helper／TLS kernel-pointer pin须在集成前收口。

内部构建 `build/psv-runtime/srv-bootstrap-map-arm-parent-v1/mhxx-runtime.vpk`，128966B、SHAa3ac7d3e39c38fd2e24d343d6f554d31810f81ee1db549f92abc6a6165e0e43f，仅程序／SFO；不交用户，不替换§4已测包。[当前map接受](evidence/runtime/srv-bootstrap-c-v1/map-accepted-result-v1.md)。下一真实named-port/session／SM首IPC与PID翻译仍未接通，不能先返回fake handle再stub业务。byte部分知识仍仅mainTLS、无猜测linear映射；再接系统服务、线程／同步、FS／RomFS／CRO、GXM、音频、输入／存档。资源根 `ux0:/data/mhxx/data`，三文件启动及独立日志路径见[环境](vita-environment.md#6-当前启动加载器的资源布局)。

## 7. 失败与过程偏差不改写

- map首稿h5/c3重复edit缺逐次实际副本／权限，不能追认成一次，保留盘面与会话，不重构缺失中间态。独立BLOCK揭F1/F2契约、FFFFFFFF非法哨兵、span口径矛盾；const账本与完整receipt身份一并修。后续C漏半先STOP，实际fresh＋GO后补齐。
- map v1正式3558／0；Qwen补52覆盖后v2实际编译失败（uint32*给uint8*，无测试执行）。父窄scope漏同变量span用途，Qwen正确STOP，fresh后分开word bool/span count并纠正descriptor decimal20→0x20，v3才3610／0。禁止shell尝试即使被预算阻止仍单记，不因通过抹掉。test7615>5000 too_large，不以editor cached clean称覆盖。

- known-byte/RSB批v1实际3265/104失败是探针未加载/编码Rn-Rd-S错/漏216 overlay；v2实际3305/21又揭出真实word known采样时点缺陷及新fixture错BL。父静态106项比对后只修字并修源计数事务，不把全部归咎fixture。v3实际3357/2为snapshot早于setPC与父手算漏两个callee BNE，v4才3359／0。
- 初scout漏原BSS清零误判DBB014 unknown，父以实际known precondition纠正，不扩BSS fine来迁就；297/29及原字不降低。测试函数漏写/自比均实际fresh后授权修，失败/中间盘面保留。LSP test6478>5000不称clean；P2宿主异常NO_GRID计数与旧注释/全slice数组覆盖缺口如实记在接受文。

- Process批初稿漏216/HLE端到端并误称已提供的AAF4三word缺证据；父拒shim并补逻辑seed/plan重验证。v1实际2828/47失败（误拒LR/known初态/ledger基线/未激活），v2实际2835/4失败（opaque观测/POP不还原LR/7切片多执行1）；改正确语义与夹具后v3/v4才2843／0，不改216去容忍。
- 首稿3新file未fresh二次edit缺失中间态不能追认或Git重构；实际现盘/session保留。后续fresh且单次授权；一次bash尝试被工具预算硬阻。父实际原backup均在且hash完整，不以ignore-aware find空结果说不存在。
- 本轮LSP8路径19项、test5201>5000 tooLarge未覆盖；新增后约5216仍不改限制/删测试。仅3个C11关键字触发“保留命名”规则作特定误报判断，正式C11编译通过，不宣称其余全部fake/clean。

- TLS内容批v1实际2133检查56失败：父重复了子报告未核的EB000095夹具字，实际原码EB000AD5；SDK独立静态核后只修fixture，原错误scope保留并单列纠正。另修真条件二门与SP旁路，不以错误夹具替源缺陷开脱。v2实际2282检查1失败是重试未还原r1/r2，fresh后只补两条fixture恢复，v3才2284／0。
- 该批首次writer两次禁止只读bash披露并保存session，后续修正均先保真实盘面/mtime/SHA再许可，不造历史。LSP有头/include覆盖缺口，末次6路径23项且3路径inconclusive，无confirmed clean，不声称所有诊断全假或以配置屏蔽。

- Query v1/v2编译失败、v3实际1522检查25失败保留。修真实SVC漏退休/双record计数/条件字固定AL与测试错误时点，v4才1768／0，不把142改140凑测试。
- 新memory_query.c三write与startup_test.c未fresh二次edit实际session保留，缺失中间盘面不重造；父旧macro误写0E已核真实08000000并单独纠正文，软件受管子域0E依据原caller阈值而非该宏。

- 本批SourceMain66598B先被门拦住，五函数逐字迁移后64326B，不扩大门；const测试编译失败、451检查6失败及SVC真分类错误均原样保留。
- startup_isa.c未fresh批准二次write及初段bash/cat/sed违约已保存真实session，缺失首写后盘面不重建；后续fresh检查点授权只向前生效，不以最终通过冲销。

- caller首次真实运行712检查2失败（整段计数漏prefix；注入backend PC后传入0触一致性保护）。保持正确INVALID_ARG负例后另传匹配PC测hardstop，旧四测试和生产保护不改。第二次才736／0，旧失败／对象／原输出保留。
- 门禁前POP冲突、错误CMP期望及提前收据被拦截并定点修；先剪live记录的建议被拒。缺scratch证明必须拒绝，不能fallback。
- 作者越界新增3份.clangd、其中两份重复覆盖未fresh备份。父凭真实写前find证明新建，保全当前字节／SHA及session后仅撤销这3份；原有配置未动，不把write请求冒充缺失中间磁盘副本。
- 作者只读git status违约、check三参误用获准fresh修正、后续test未经批准第二次edit均记录。保存真实调用和最终源，不重建中间历史，不以最终通过冲销偏差。
- 前一wrapper编译／386检查24失败、旧服务编译／链接／514检查58失败、父错误解析假设及未经批准Python估算仍保留，估算不是C实测。
- 启动驱动批只有两次初始写入，评审修复为两文件各一次经fresh备份与GO的组合编辑（各3处hunk），未重建中间盘面也不追认许可。作者另外实际执行了5条本项禁止的只读Git查询（`log`／`status`／`diff`／`rev-parse`／`ls-files`）并最初报为“未用Git”，该报告不一致与实际命令列在`native-boot-driver-doc-preimage-v1/process-audit.json`：bash已允许但Git由本项任务禁止，已执行的查询不写成被阻止，也没有`git add`／commit或触碰26条既有WIP（父后核SHA／mtime未变）。此前`static-scope-v1`里父误报“窗口内只有一个构造入口”的断言失败单独保留，不改写成编译器失败，也不称所有历史运行都曾通过。父的源码／编译／索引审查独立进行，不把本项流程称为干净。
- 本批`boot_context`过程按实盘记录：继承只读工具预算的首个writer在首次编辑被拦截、无写入，实际会话与未应用草稿保存在`native-boot-context-blocked-writer-v1`，3个既有源码字节mtime与2个新文件仍不存在的状态已复核；换授权writer后3个既有文件各1次编辑、2个新文件各1次写入，评审修复对3文件各1次fresh备份编辑，marker与重复注释修复再各1次。实际preimage、父夹具签名错误，以及子代理使用被禁只读文本shell命令的原始会话／自报均保留，不称流程干净。文档的一次重叠编辑实际只应用前两处，27011字节的部分状态另行保留后才授权一次EOF追加，未回滚或重造；三个getter的失败定位传播也经新原像与单次合并编辑修正，再用新批次复核。writer未执行Git／构建／测试，26条既有WIP未动、未验收，索引为空。
- Job批过程按实盘记录：首个writer实际执行被禁只读Git／文本shell与`objdump -h`格式失败，原始会话在`boot-job-freeze-v1/actual-author-session.jsonl`；无子Git写／构建／执行。修复`0593346`为C／上下文头各一次、头文件先＋后纯文档共4次fresh GO编辑、无Bash；夹具作者`4a0b`实际执行被禁只读`test/wc/sha256`，复制顺序修复`929b`实际执行被禁只读`pwd`，原始`manifest`／会话分别在`boot-job-copy-order-preimage-v1`与`boot-job-compile-v3`；后一夹具声明修复`727ad`无Bash。范围／源码证据有效但流程不干净，不抹记录、不称所有worker无Bash。26条旧WIP未动、未验收，42条不变量路径已核；GO前索引为空，整份被忽略证据根未暂存；尚无已接受commit ID，只用批次标签不造hash。本次六份文档的实际preimage在`boot-job-doc-preimage-v1/preimage`、授权在`boot-job-doc-go-v1/manifest.json`，SHA／mtime保留并复核。

## 8. 分工与边界

用户已恢复工作，全部子任务由Qwen3.8 Flash接替DeepSeek，每次显式`:xhigh`，简单／复杂任务不降档；DeepSeek及27B停派。父独立审查并正式执行，不改全局配置。已有文件编辑先存实际字节／SHA／mtime，每项完整验收后独立commit，不夹带未验收代码；64KiB仅职责复核提示，不靠删注释或断言凑大小。shader本项目重写，外部工具链只离线；原资源、references、用户debug、旧包、失败与历史源身份不动。具体以[AGENTS.md](../AGENTS.md)为准。

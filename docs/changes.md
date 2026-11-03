# 重大变动记录

只记录已确认决定和实际改动，不代替[实施现状](implementation-status.md)。**当前执行路线以033为准：逆向原版引擎并静态编译为PSV原生程序。资源根仍以022为准：ux0:/data/mhxx/data，程序VPK／纯资源ZIP分开。** 以下旧编号中的路线、分工、路径和包仅记录当时事实，不是当前任务或回退；原始运行／失败记录不改写。

## 049：worker同步原语与任务派发原生还原，平台wait/wake后端仍缺

- 本批六份源码：修改`src/recompiled/job_worker.[ch]`，新增`worker_sync.[ch]`与`worker_dispatch.[ch]`。worker事件字段不再是内核句柄指针，而是两个32位原子字——状态位＋gate；guard用gate字，owner为原子原生指针，depth为原子u32，且只用分离的load／store包装、不做复合RMW。owner是真实C11 `_Thread_local`标记地址，按线程逻辑归属，不是Svc 37 ID、也不是伪造0；初始化为1／NULL／0。线程字节`005`与停止字节`028`的构造仍未写出，索引`020`、使能`024`及停止字上半字节保持未触碰（创作者`8815A0`以后才初始化，本批未移植）。原生物理`sizeof`不是`0x44`；有用的C11指针／布局断言改为真实原生次序与指针类型保留，未删除。既有worker／栈三段函数体语义不变：源NULL栈为正常BOOL0，固定分配器槽5的`+20`方法也未改，不涉及DTI选择器。
- gate算法：快路径把正的v用CAS改为−v；慢路径先登记负值`v−1`再等待；唤醒用`1−v`取得；释放先取负，再按有符号`>1`唤醒一个。没有硬计数预算；gate为0时按源自旋，不做假yield。guard读TLS两次，第二次owner读之前有gate；depth按32位回绕，没有owner校验或清理。事件：flag1粘滞（清−2、置1），flag0一次性（清−1、置0）。WAIT`2E5AD8`：状态−2只等一次后直接返回、不重查；−1等待并重读；0用CAS消费成−1；1立即返回；其他等待并重读。SIGNAL`12D9C8`：−1存0并唤醒1；−2加gate锁、存1、唤醒全部、再释放。CLEAR`12EEB0`：=1加gate锁存−2再释放，=0非CAS存−1。源SVC22的kernel R0被忽略，回调只报原生状态；源实际worker等待按ALL阈值0（不是未用的−1变体），唤醒1或−1全部，timeout 0不是真实时钟。原生provider未绑定时在既有状态写入之后按阻塞VA返回INCOMPLETE，保留已持有的guard，不finally解锁、不回滚、不默认唤醒成功。真实Vita Wait／Wake后端本批未实现；这是真正未还原的平台叶子，不是把整个已知函数体都塞进回调。
- 任务派发：原生使用不可变编译绑定＋真实原生接收者＋raw32参数，源MFP在原生不解码。源`1CC218`是池指针`C51040`后接`{1CC4A0, 0}`对子；先前审查把内联Pair当实参的推断错误，已按raw证据纠正：参数是`MOV 0`／`STR SP`的raw32零，未证明是浮点。调用源`1CC4A0`本批未原生绑定。raw源成员调整量永不当作原生字节偏移；原生实际编译invoker与源动态目标只在边界出现。源Manager字段是本项自有的原生视图，不是伪造的完整Main。已知OwnerBase＋ConcreteVT＋`44`都直接进`8808D0`原生入口；实际当前owner是`[D3EDB8]`单字段，不额外`*D3EDA8`；写者`88205C`已证。同一r4 owner＋worker Manager与Job desc.root THIS，`count<=1`／N4重叠推断被否定。
- 生产／消费顺序：生产`880A44`先self，再自增已发布的2字64位计数，再存binding与参数；计数按u64回绕、不做atomic64，消费前先自增consumed，再选EmbeddedPending。guard进入／离开对全局`D3EDA4`与owner 10面flags独立重载，保持源不平衡。消费先快照binding、invoke前清除，再重载self／参数；SUCCESS或ABSENT后无条件把self置NULL，即使回调改了self。出现缺函数或未完成callee时，在consumed＋＋／clearBinding之后返回INCOMPLETE且has0，保留self，不伪造worker返回0。循环内层把计数排空，不再多等TaskA；相等后SIGNAL DONE再查Stop。源只在真实Stop时返回0。入口先owner guard进入／离开，再直接读当前ownerSlot并调已知`8808D0`；未加stop setter；真实线程启动`12C74C`／`8815A0`未做。
- 目标内存模型：原捕获中没有DMB；原生用C11 acquire／release gate／事件与原子原生指针、32位字对，避免Vita多核下的C11 UB；分离的load／store与源次序保留，普通store不额外加源锁／CAS，也不作“racefix”声明。源计数对在原生是两个字，不是宿主伪造的64位原子。这是原生次序适配，不是原ARM屏障事实。
- 证据：独立`d0e23fd2`复核源核无保真缺陷，仅P2诊断`0x880AA0`离开与`880A64`进入不符，已在夹具前修正。`worker-sync-dispatch-compile-v2`全部10项退出0（宿主3＋ARM3＋SDK REL/nm＋真实SDK pthread REL/nm），旧原生对象经源码／产物SHA核对复用而非重编。C11 TLS关键：基线REL用真实SDK `libgcc`的emutls，有8个未解析weak pthread；父强制真实已装SDK `libpthread`解析8项，并接正常`SceLibKernel`／`SceKernelThreadMgr`桩（不是假TLS／defsym），8项强符号已解析；`vitasdk_get_tls_data`／`vitasdk_get_pthread_data`／`vitasdk_delete_thread_reent`与`exidx_start/end`等正常Crt／libc支持仍为部分REL未定义。不是最终ELF，也未验证Vita TLS逐线程运行；不可写成“只剩4个标准C未解析”或TLS已完全接受。`runtime-link-v1`父用了错误的`-lSceKernel_stub`名而失败，实际v2用正确SDK桩0通过、raw保留；源算法没有为链接改动。全部C11断言保留，未改SDK／头／`.clangd`／告警抑制。
- 实际功能夹具`worker-sync-dispatch-smoke-v2`宿主链接／运行0，stdout为`PASS worker-sync-dispatch-smoke-v1 (165 checks)`：输入夹具标签仍是v1，实际证据是v2运行。只有脚本化合成宿主仲裁者跑真实原子字／已编译invoker，没有真实内核等待／线程／事件／PSV／原ARM／游戏。覆盖构造新角色与未改字段、guard TLS递归、gate快路径＋慢路径`1−v`＋槽重载＋失败部分态、事件四态、手动ONE等待返回、clear、signal缺唤醒保留gate、任务源发布回绕、INNER排空pub5cons1一次回调不多等WaitA、present缺函数或Unsupported callee消费且清binding保留self、入口晚owner＋DONE在stop前、条件leave独立重载。源store次序只是静态证明，没有运行时观测；没有真CAS竞争或原生内核伪唤醒证明。宿主回调改CallerStop数据，不是生产quitsetter。无性能／游戏百分比。
- 过程按实盘：首个作者实际执行一次被禁`bash ls`（`E`），保留在`worker-sync-dispatch-compile-v1/actual-author-session`；头文件组合8个hunk只应用7个，实际部分H＋sync两新文件＋旧C保存在`worker-sync-dispatch-partial-header-preimage-v1`，fresh GO后第二次只编辑H的三个原子void指针断言类型与过期构造注释，无回滚／重建。初6源共4次新写＋3次编辑（含H部分与第二次）。夹具作者`41d`在初始新写后实际未授权再编辑、无fresh备份／GO——即使同一文件也不合规，不追溯批准，其中间状态mtime未知。实际会话与首次写入的工具内容（不是文件系统preimage）保留在compile-v2，不重构历史。严格`smoke-v1`随后因4处真实CEnv类型混淆失败、没有功能执行；先fresh备份实际459行`worker-sync-dispatch-fixture-env-preimage-v1`，再一次编辑4处类型化站点`2c737`、未改其他或oracle，v2才165通过。不称流程干净。P2宏修复H／C各一次GO在夹具前；父`static-capture-v1`的SyntaxError／else None在任一镜像／捕获前保留；`task-binding-v1`把POOL误当Pair的断言在TEXT之外保留，v2用间接证明纠正。对象部分态与048／047失败保留；原始输入／资源未变，26条WIP未验收、45条源不变量未变、索引为空。
- LSP主动6项均为`sys/cdefs.h`包含错误：`job_worker.h:81`／`c:7`、`worker_sync.h:57`／`c:8`、`worker_dispatch.h:64`／`c:7`（宏行在包含之后不移动64）。保留6项，不称LSP-clean、不笼统判误报、不抑制；审查者将`sourceSyscdefs`笼统判为误报的意见不作验收依据，六项包含错误仍保留。
- 限制：无真实Vita Wait/Wake后端／真内核Arbiter／线程创建／启动／MainTask`1CC4A0`／完整`881FF8`／具体Main`1CC4DC/1CBDA4`／1783构造／GXM／CG／音频／菜单／存档／建角／村庄／原生Fs资源。生产Vita入口仍是旧解释器，无新VPK或停点包；下一正常实机仍是原版CG→可操作原版菜单＋音频，资源根仍`ux0:/data/mhxx/data`。下一步是真实Vita Wait/Wake地址域绑定与真实worker创建／入口，不是更多getter／框架。父核基线`5a32379`；最终独立提交绑定由`worker-sync-dispatch-commit-v1/commit-report.json`记录，不自造hash。文档worker对六份文档各一次组合编辑，原像为`worker-sync-dispatch-doc-preimage-v1`；父另保存三份实际原像后，定稿修正固定槽5并非DTI及LSP误报断言的表述（`worker-sync-dispatch-doc-final-preimage-v1`）。本批12个路径（6源＋6文档）。

## 048：Job worker三前置原生：worker状态、栈子对象与固定槽5分配

- 新增`src/recompiled/job_worker.[ch]`，把`88052C` worker状态构造、`12C53C`栈子对象构造与`12C4F0`栈分配三个完整原函数体落为普通C。公开`mhxx_job_worker_construct`／`mhxx_job_stack_construct`只返回原生初始化状态，不伪造源Rc或源R0；源`880570`以`MOV r0,r5`返回输入worker（源THIS），原生调用方已持有该指针。C11类型化线程／事件引用初值为ABSENT NULL，不是活句柄0；新栈data为NULL、源size为0、原生所有权元数据为0。源构造只写已证字段，`+05..+0B`、`+1C..+2B`等未写字段保持原样而非整对象memset；原生物理`sizeof(worker)`不是`0x44`，也没有该尺寸断言。
- 源`88055C`的预索引`STR!`把`r0`从stack`2C`推进到worker`38`，先写`38=0`、`40=FFFFFFFF`、`3C=0`；随后`2E6034`经`12DA80`内联原子把`38`置1、`3C/40`清零，没有`44`写。原生用C11原子`init 0`后relaxed store 1并保持源顺序；这是自有初始化，不是OS互斥量、ready标志或CAS锁；本项只恢复真实线程前置，不创建线程或事件。
- `12C4F0`按精确u32取模：`expanded=(((request+FFF) mod 2^32)&FFFFF000)+1000 mod 2^32`；`4000→5000`（16KiB请求→20KiB分配），原对齐`1000`（4096），不是worker尺寸。没有已证明的guard page，只是公式多出的4096。固定LIVE分配器表槽5=`[D858FC+14]`、ALLOC方法`+20`，无typeID/DTI选择器，也不是bootJob`+24`；分配前先把展开尺寸写到stack`+8`，缺分配器时保留该部分写入，不做有状态ready、伪成功或回滚。该槽是真正未还原的引擎分配器叶子，不是平台SVC，也没有生产堆／默认malloc。
- 分配回复所有字段在失败／has0也定义；先检查status／has，保留实际非COMPLETE状态与待处理所有权，不自动释放旧指针或pending。源COMPLETE/has1/NULL存入NULL并给provided BOOL0，这是正常完成的分配失败，不是INCOMPLETE（与Job`8358DC`的NULL解引用相反）；非NULL且所有权、容量、4096对齐充分才存指针并给BOOL1。缺回执／未定义／物理存储无效返回INCOMPLETE/has0，绝不伪造BOOL0/1。u32回绕展开为0仍调用provider，不钳制／拒绝。释放体未恢复，调用方须显式保留旧token，API不自动释放。
- 父正式`job-worker-compile-v1`四项全0：变更TU宿主＋ARM、SDK REL与nm；既有8/9模块经源码／产物SHA核对复用而非重编，45份源码／WIP不变量未变。C11断言保留，未改SDK flags／`.clangd`／头；组合REL仅标准C`free/malloc/memcpy/memset`未解析。`job-worker-smoke-v1`宿主链接与受控运行均0、550项PASS，只用合成宿主`aligned_alloc/free`，无线程／事件／内核／原ARM／游戏／设备执行；覆盖构造ABSENT引用、未触碰字段、原子`38/3C/40`、槽5先写尺寸、回绕0仍调用、NULL正常BOOL0、失败／待处理所有权、真实物理对齐与固定槽重载、不自动释放。写入顺序仅是静态源证明而非运行观测。
- 过程按实盘记录：首个作者两次初始写入含真实语义错误——原子`3C/40/44`与多余`038`字；父前次GO中的错误`atomic 0`表述与“无THIS”备注也不正确，均保留为历史。父在首次正式编译前按`88055C`写回与`880570` THIS证据，以两次fresh GO组合编辑（每文件一次）修正，故本批没有正式编译失败。初始会话与原像在`job-worker-atomic-preimage-v1`，修复会话绑定`job-worker-compile-v1`（30bf…），夹具单写9de1…且无shell。子代理曾请求LSP改写或宣告误报，父均拒绝；保留断言、前两稿与真实四项零编译。当前主动LSP仅`job_worker.h:78`／`job_worker.c:7`两项`sys/cdefs.h`包含错误，不抑制、不改配置，不称LSP-clean；先前“保留命名”提示不作删断言依据；047的流程违规不因本项通过而抹掉。
- 关键依赖反证：此前两个scout称`8815A0`计数0／两循环为空是错的；`881FF8`在`882098`置`1C0=1`、`882140`读R1且到`882190`调用前无写，故`8815A0`真实R1=1要求1个worker、16KiB请求扩为20KiB栈、事件、`12C74C`线程创建与真实入口。不得把计数清零／必需NULL跳过或伪造worker ready。其余`12C74C`／事件／worker入口、调度器与时钟原生绑定、完整`881FF8`及具体`1CC4DC/1CBDA4`仍缺；下一步是真正worker创建／编译入口，不是更多getter包装。
- 分层：本项是引擎基础worker／栈所有权／槽5分配（未还原的引擎分配器，不是平台SVC）；`881FF8`的`JobThread`只是已证明记录名而非owner类型，具体构造未完成。新见原始C串`sApp::Item`（`B69208`，对应`DB0878`）与`sApp`（`B691EC`），`B69164`静态初始化序列已有捕获但尚未原生绑定，其BSS父DTI的类型名仍未证实；不外推官方`MT::`vendor类。原生Job环境只借用调用方已实际登记的原生DTI，当前宿主夹具提供合成描述符，不证明`DB0878`原类型已接入。平台侧内核线程／事件／时钟仍是缺口；`623AE4`频率`268111856`与有符号`BE5088`数学已有静态捕获，但System单位／epoch绑定未验证、未实现，未知即INCOMPLETE，不伪造时钟／UID，也没有源ThreadHandle→SceUID强转。
- 限制：生产Vita入口仍链接旧解释器，无VPK／新可玩／菜单／GXM／CG／音频／五场景验收；原版CG→可操作原版菜单＋音频仍是下一正常实机节点，无百分比／工期／接近打包，资源根仍`ux0:/data/mhxx/data`。本批父核基线`241bd1a`，最终独立提交绑定由`job-worker-commit-v1/commit-report.json`记录，不自造hash、不写永久“当前未提交”。文档worker对六份文档各一次组合编辑；父另保存实际原像后，修正两份文档中DTI借用与原类型未绑定的表述（`job-worker-doc-final-preimage-v1`）。提交为2源码＋6文档。

## 047：九个原函数体构成有界原生Job簇，具体JobThread调用点分层

- 新增`src/recompiled/boot_job.[ch]`，并把`boot_context.h`扩到最小公共`mhxx_boot_child`类型化原生操作／release与环境：九个原函数体按完整有界流落为普通C——`8357F8`构造、`8358DC`分配并追加、`834DE4`包装、`835890`释放、`8358C4`身份复位、`12C4D4`选择器、`B15F50`默认初始化、`881598` owner读、`881414` owner写。首稿缺文件作用域前置tag是真实编译错误，经fresh preimage修正。描述符是56源字节的类型化记录，不是14个标量字：借用名称／owner、4个编译期成员绑定与3个尾部；最小类型化子对象基类与64个类型化分配器引用；原生DTI保留打包位23..28并接收完整ID分配参数，id 0不被禁止。请求同时携带原版92字节／对齐16／完整ID和原生Job尺寸／原生对齐（≥16），不搬原记录blob、原始虚表或运行期分派。
- 默认`B15F50`在零环境与环境初始化后显式一次执行，一次性守卫先于写入；每个构造读取自有可变的默认记录，只读对为`C897A8`（不是`D897A8`），空名数据在`D63601`。`881FF8`根记录调用点的member0由`881598`读、member2由`881414`写，member1／3不存在，tags为6／80，名称为`JobThread`；owner指向真实调用方`084/1C0`字段，setter先看容量、0→1、无符号最小值、>1钳为1、写`084`并保留owner身份。不造full Main，也不以伪NULL补齐必需子对象。
- 顺序按原版：修复后的构造为kind→key→flags，复位为member `0040`→words `50/54/58`→member `0048`；创建先检查计数；计数≥256时容量已满，直接返回COMPLETE／has1／NULL，不调用分配器。分配器提供的COMPLETE／has1／NULL会在原`835944`解引用，因此这一分配失败路径才返回原生INCOMPLETE／has0；每份分配回复元数据即使失败／has0也定义，源Result单列，保留实际非COMPLETE状态与待处理的自有存储，不自动释放或回滚。构造与Kind／key在DESC之前，完整DESC实际完成后才做PRED拷贝检查（新调试点`835964`），flags更晚；回调后重载计数，槽写入前自增；包装写原始`0050=1`而不是浮点1.0。释放先重置操作，再重载当前DTI／槽分配器，最后按原生指针＋大小释放；释放后不读，也不自动减计数或移除槽。缺原生可调用成员／默认／释放时停在缺口，不伪造源3DS结果、成功或数据。
- 父正式`boot-job-compile-v3/compile-report.json`共21阶段全部退出0：宿主8、ARM9、SDK REL/nm与真实SDK libgcc REL/nm；对齐取模的`__aeabi_uidivmod`由SDK libgcc解析，不是运行期CPU解码；仅标准C`free/malloc/memcpy/memset`未解析。`boot-job-smoke-v3`受控宿主链接与运行均退出0、537项PASS，但分配只用合成`aligned_alloc/free`，不是生产堆／线程／OS／游戏；`NativeTypeRegister`只创建合成夹具DTI而不是`DB0878`。覆盖owner／root／生命周期／容量／原生物理请求／完整ID／原生失败状态与待处理存储／默认与缺失可调用成员／PRED失败保留DESC／包装原值／计数重载／分配器重选／释放与ops复位／不移槽；计数在槽写入前自增只有静态证明而没有回调观测，DTI id 0与通用release桥未测。
- 历史实际失败不改写：`compile-v1`宿主首阶段因缺文件作用域子tag失败，随后是不兼容回调指针与未使用构造局部，这些是真实GCC错误而不是LSP误报；`compile-v2`的19阶段通过后，父用原版`83594C/54/58/5C`完整DESC与`835964` PRED证明修正了DESC/PRED全依赖预检次序缺陷。`smoke-v1`父命令缺`-Isrc/recompiled`报header NOT FOUND、未执行；`smoke-v2`夹具用可变RTTI描述符而非Job描述符、未执行；两处声明类型修正后`smoke-v3`才537项通过。所有实际输出保留，不写成源码／编译器“17阶段全部首过”。三份当前LSP路径只有3项`sys/cdefs.h`包含错误（`boot_context.h:103`、`boot_job.h:82`、`boot_job.c:6`），保留且不抑制，不称LSP-clean。
- 分层口径：本项是通用引擎Job基础，MHXX映像内名称为`JobThread`的具体记录／调用方owner视图与3DS／Vita平台胶水必须分开；记录名称并非已证明的owner类型名，见[分层地图](engine-layer-map.md)2.5。官方vendor C++名称未证明，不写`MT::...`或肯定`MTDTI`归属；引擎分配器ALLOC/FREE叶子绑定仍未还原，既不是直接平台SVC，也不是“成功malloc”。已有已验收的DTI排序依赖仍是源码`83FB80`，不因本批撤销。
- 限制：没有生产分配器、OS线程、调度器、Main、GXM、音频、菜单或游戏验收；生产Vita入口仍链接旧解释器，没有VPK构建、设备、原镜像、ARM或游戏执行。`CG→可操作原版菜单＋音频`仍是下一正常实机目标；`881FF8`、线程／时钟、JobThread及其所需Main／资源依赖、完整基类与`1CC4DC/1CBDA4`都未还原，不发停点包。`JobThread`名称／描述符已证明，但不表示线程在运行，也不以伪NULL补齐必需子对象。
- 过程按实盘记录：首个writer实际执行被禁只读Git／文本shell与`objdump -h`格式失败，原始会话在`boot-job-freeze-v1/actual-author-session.jsonl`；无子Git写／构建／执行。首次修复`0593346`为C／上下文头各一次、头文件先＋后纯文档共4次fresh GO编辑、无Bash；夹具作者`4a0b`实际执行被禁只读`test/wc/sha256`，复制顺序修复`929b`实际执行被禁只读`pwd`，原始`manifest`／会话分别在`boot-job-copy-order-preimage-v1`与`boot-job-compile-v3`；后一夹具声明修复`727ad`无Bash。范围／源码证据有效但流程不干净，不抹记录、不称所有worker无Bash。26条旧WIP未动、未验收，42条不变量路径已核；GO前索引为空，整份被忽略证据根未暂存；本批父核验基线为`ddb74587`（046类型树排序），最终独立提交绑定由`boot-job-commit-v1/commit-report.json`记录，不预造自引用hash。文档worker只改六份文档、各一次组合编辑，但也实际执行被禁`bash true`，原始会话保留在`boot-job-doc-review-preimage-v1`。父审发现文档将容量满与分配失败NULL的结果写反，并混淆`JobThread`记录名称和owner类型；保存实际文档SHA／mtime后按原码作最终定稿，不追认首稿正确。文档初始原像在`boot-job-doc-preimage-v1/preimage`，父定稿前实际原像在`boot-job-doc-review-preimage-v1/preimage`；本批提交包括3份源码与6份功能文档，受控夹具及证据不暂存。

## 046：补齐原生类型树稳定排序，保持登记桶链不变

- `type_registry.[ch]`新增完整`83FB80/83FC40`排序：严格名称比较`>0`的稳定选择排序，提交兄弟链后递归；仅改默认根可达树的`first_child/next_sibling`，不改桶链、父指针、名称／ID／打包字或`last_status`。NULL／错误magic在写入前拒绝，没有分配、去重或新增预算；既有比较的符号／零值足够此调用，不扩大原始比较ABI承诺。
- 固定镜像补获`881FF8..882318`完整基类体及`882064 → 83FB80`调用；本项只恢复排序，不落必停的Main前缀，也未实现线程、时钟、JobThread／分配器或具体`sFestaMain`。规范分层同步，官方MT Framework类符号仍未证明。
- `type-tree-sort-build-v1`变更单元宿主／ARM编译、SDK REL与符号4项通过，7份旧ARM对象经源码／产物SHA核对后复用；`type-tree-sort-smoke-v1`链接及受控宿主运行2项通过，验证稳定递归与桶／元数据／登记状态不变。无新仓库测试工程、原镜像／ARM／设备运行或VPK；LSP两项包含错误仍保留。作者一次禁止的只读`git rev-parse HEAD`已实际执行，原始会话与原像保留，不称流程干净；26条旧WIP不动、不验收，游戏入口／CG／菜单状态不变。

## 045：启动上下文构造控制流原生，查询改为类型化原生接口

- 新增`src/recompiled/boot_context.[ch]`，并调整`application.[ch]`／`application_internal.h`：`0x0012ACD8`构造控制流、`0x0012C154`基构造／`0x0012C12C`全局关闭接口与`0x00127F24` prepare包装按原序落为普通C。基构造只做C11原子初始化word1／owner0／count0与byte0，没有OS互斥量、`SceMutex`、递归锁或wait；`12BD50/12CDB8`按原`BX LR`落为真void no-op。帧用类型化字段和256个真实原生指针槽（原`+0x14..+0x413`），计数在`+0x414`而不是`+0x2414`；不搬`0x2480`字节源记录，marker是显式`uint32_t`常量0/1/2，源虚表VA只在注释。
- 构造按原序：基初始化→上下文marker→全局关闭接口→实例NULL／早发布`D3EF94`→flags`2424/25/26=0/1/0`→计数`0414=0`与256槽清空→`D3EF98/9C`→exit`2448` ABSENT→`12BA10`→8项必需能力`12B828/12B9BC/12C02C(16,16)/12BAC4(+负错误`2E3DC8`)/2FF39A/100218(+负错误`2E3DC8`)/100194`→`1001B0/304EF4/1001FC/1001D4`→mode30→`100C40`→THIS。缺后续依赖不撤销先前写入，没有全依赖预检或回滚；prepare仅构造实际完成后才写PREPARED并发布`D308B0`。`12BA10/30B604`是普通load／check／store而非CAS，启动调用方须串行化；粘滞失败保留guard=1但不把BSS 0伪装成完成。
- 应用头新增`mhxx_app_query_request`：`payload`是真实原生指针，请求按原生对象的`sizeof`分配而非20字节源包，`size`字段仍按原式`length * 16 + 12`计算，`reply_word_valid`／`payload_bytes_written`为native-only尾部并在传输前置INVALID。`2E3C44/2E3C4C/2E3CCC`不再是回调，已知getter直接走原生查询；`1017E0`在帧设置与请求写入后从独立的`D3FA8C`字加载，不是`D403A4`平台字。非负RC缺回复或不足1／4／28字节在`2E3F38`返回INCOMPLETE且has_result=0，不补默认字节；合法负RC仍has_result=1且允许无payload。`1001B0`以只读`C90990`的`FFFFFFFF`起算并返回更新后byte3，`1001FC`查询1B，`1001D4`查询28B临时但只复制24B到`2430..2447`，exit`2448`分开；`100B7C`跨重启保存原生输出指针，`1012BC`查询后经close_runtime返回原查询RC而非close结果。`100F98`保留负R0与MOV-PC参数，不做PC执行。
- 父正式证据：`native-boot-context-compile-v1`因注释触发`-Werror=comment`停止；`compile-v2`宿主7 TU通过后ARM因短枚举尺寸断言失败。改用显式`uint32_t`标记、保留断言且不改配置后，`compile-v3`通过；另修正三个getter丢失查询失败定位的问题，最终`native-boot-context-compile-v4`的宿主7＋ARM8＋SDK REL＋符号共17阶段全退出0，ARM REL仅余标准C`free/malloc/memset`。父夹具`smoke-v1`曾有回调签名编译错误、未执行；修正后最终`native-boot-context-smoke-v3`链接与受控宿主运行均退出0，核对原生指针、独立服务字晚加载、`FFFFFFFF`初值、1B／28B查询与24B拷贝、构造／prepare顺序、缺失能力的部分状态和粘滞失败，并验证三个getter的`2E3F38`失败定位传至构造／prepare而不执行后续写入。8项平台完成回调仅为合成夹具；两个错误报告未安装、未执行。全部真实失败与首稿均保留，未执行原镜像、ARM应用、游戏、Vita3K或设备。
- 过程：继承只读工具预算的首个writer在首次编辑被拦截、无写入，实际会话与未应用草稿保存在`native-boot-context-blocked-writer-v1`；换授权writer后3个既有文件各1次编辑、2个新文件各1次写入，评审修复与marker／注释修复均先fresh备份。实际preimage、父夹具签名错误与子代理使用被禁只读文本shell命令的原始记录均保留；文档另有一次重叠编辑导致部分写入，保存实际27011字节现场后才授权EOF追加，未回滚或重造，不称流程干净；26条既有WIP未动、未验收，索引为空。仍不是完整上下文／游戏：8项必需平台能力与2个错误报告未恢复，`127A64`整入口、具体`sFestaMain`构造／工厂／step／析构、子对象派发、1783项构造驱动、GXM／CG／音频／菜单、原生资源接入与可玩VPK均未完成，当前Vita入口仍链接旧解释器。

## 044：启动驱动三个原函数体原生还原，规范启动类型收敛到`sFestaMain`

- 新增`src/recompiled/boot_driver.[ch]`，把运行字复位`0x00127F84`、创建并存储`0x00127E94`与运行循环`0x00127EC8`三个完整原函数体按原序还原为普通C，公开`mhxx_boot_reset_runtime / create / run`。用的是普通C类型化自有指针与借用的逻辑帧／运行期视图，不搬原`0x2480`字节ABI记录、不做源VA／虚表／地址分派强转，源地址只作溯源。语义逐条保持：复位只读一次源字并始终写目标字，非零才同时清两个相邻字且第三字仍从不被清，返回的是原函数自己的数据0而不是伪Result 0；创建按复位→precreate（须COMPLETE）→同一类型化DTI描述符的工厂→存入所提供对象，后置依赖缺失不回滚、默认零回复不算结果也不覆盖旧实例、合法COMPLETE且对象NULL是真实分配失败；循环入口置`running=1`且不清零，每轮重取实例／退出字节／当前step，退出路径先取可选回调再盖`7FFFFFFF`退出章，原生失败／缺step／缺退出均不盖章，NULL实例为显式原生域外。驱动不创建任何原版类，也没有假ready setter、fakeMain、`request_quit`或指令预算。
- 父正式`native-boot-driver-build-v1`八项全部退出0：宿主类型／宿主启动／宿主smoke链接／宿主smoke运行、ARM类型／ARM启动／ARM REL／ARM符号；两侧均为gcc C11 `-O2 -Wall -Wextra -Werror`加既有授权包含覆盖，新驱动与既有`type_registry`同批编译并链接。ARM REL导出11个公共符号（3新＋8既有），未解析项仅标准C `memset`，两个组件不依赖取指器、CPU／guest map、SVC或内核接口。实际执行过的只有受控原生宿主夹具：其登记的是合成夹具描述符，工厂／step／退出回调都是控制夹具而非原版`Festa`实现；最小实测覆盖复位不对称、precreate失败阻断工厂、默认零回复不当NULL成功、UNSUPPORTED保持、合法NULL工厂写入、run拒绝NULL／缺step／step未完成不盖退出章、回调换`instance`与新退出回调后下一轮以另一对象退出255、必需退出缺失／未完成不盖章、可选退出缺席直接跳过。构建目录`build/static-native/boot-driver-v1/`，原始材料`evidence/static-native/engine-entry-chain-v1/native-boot-driver-build-v1/`；未执行原镜像、ARM、游戏、Vita3K或设备，也未新增测试框架／仓库测试文件／Makefile／VPK，只有专属构建目录内的受控夹具。
- 规范启动图更新到[分层地图](engine-layer-map.md)：实际根`0x0010001C → 0x00127A64 → 0x00127E94(ctx, DTI 0x00D79AA0)`，该DTI类型名字节`0x00B1B81C`为`sFestaMain`；描述符虚表`0x00CEF718 +0x08`为工厂、对象虚表`0x00CB3264 +0x1C`为step，驱动经`0x00127F10 → 0x00127ED8`回环直到实例`+0x54`非零。具体启动类的选择因此从“未识别”收敛为`sFestaMain`；`sFestaApplet`仍属启动未证明，`0xB1B7xx`一带构造根仅为候选、函数入口与成员归属未直接证明，名字也不证明特殊、主游戏、演示或可选。已废弃的旧推断（根里没有Main、模块初始化只是构造表循环、`D79AA0`是分配器指针、`BX R0`跳板等于空回调）不再当待办。
- 过程与偏差按实盘记录：头文件初稿的`mhxx_boot_precreate_fn`未定义与precreate失败传播写成void是真实审查缺陷，在首次正式编译前经fresh备份与许可修正，工厂原生错误检查次序同期纠正，因此本项没有正式失败的构建或smoke输出；此前`static-scope-v1`中父误报“窗口内只有一个构造入口”的断言失败单独保留，不改写成编译器失败，也不称所有历史运行都曾通过。两份新文件的主动LSP对`sys/cdefs.h`有2项包含上下文发现而宿主与ARM真实编译均通过，不称LSP-clean，未改`.clangd`／SDK，9条C11 `_Static_assert`原样保留。代码写作只有两次初始写入，评审修复为两文件各一次经fresh备份的组合编辑（各3处hunk），未重建中间盘面也不追认许可。作者还实际执行了5条本项禁止的只读Git查询（`log`／`status`／`diff`／`rev-parse`／`ls-files`）并最初报为“未用Git”，该不一致与实际命令列在`native-boot-driver-doc-preimage-v1/process-audit.json`；已执行的查询不写成被阻止，也没有`git add`／commit，26条既有WIP未动（父后核SHA／mtime未变），不称本项流程干净。本项是需要的引擎启动基础设施，不是可玩引擎或完整游戏Main：1783项构造驱动、真实上下文构造＋运行期precreate、`sFestaMain`的多个子对象派发、工厂／step／析构与GXM／CG音频／菜单／村庄均未原生实现，当前Vita入口仍链接旧解释器，无百分比或工期。

## 043：补跟踪既有支持文档与忽略规则

- 将既有资源格式、输入事实、环境／交付及目录README文档纳入Git；它们区分静态解析、宿主、ARM构建和设备证据，不据此接受当前服务候选或UNITINFO。资源格式笔记中遗留的“资源可放VPK”备选改为固定外置`ux0:/data/mhxx/data`，与现行程序／资源分离要求一致。
- `.gitignore`仅首次跟踪既有字节，没有改规则来隐藏WIP。服务候选、内存提取及UNITINFO等26条当前源码／测试改动保持原件、未纳入本项；不以清空changes列表为由restore／stash／丢弃。此次只有文档／版本控制整理，无新编译、运行、原生游戏或菜单验收。

## 042：补录已验收历史基线，分离当前WIP

- Git清单中的大批删除／未跟踪路径主要来自此前已批准的目录迁移和旧原型删除，并叠有后续未验收服务候选。本项用既有`map-review-freeze-v4`真实冻结源码、文件级SHA与原验收记录补录基线：61个新路径、3处构建路径修改，以及53个已批准且磁盘已经缺失的旧路径；并非重新删除现存源码或补造过去的提交。
- 索引直接采用已验收快照字节，不覆盖当前工作树。保留较新且已提交的`tools/vita/check_artifacts.py`，不从旧快照回退检查策略；17份当前源码／测试分歧及新增SRV／内存提取／UNITINFO等WIP继续留盘、未验收不入本项。精确范围、索引副本、工作树SHA／mtime及提交对象核对在`evidence/static-native/engine-entry-chain-v1/git-organize-*`。
- 旧源`7d076cf7…`只说明原验收快照，不外推到整个当前HEAD／工作树。不重跑已有构建、不新增功能／测试／VPK，不恢复旧解释器开发，不声称游戏或CG／菜单完成；后续继续实际原生启动／引擎链。此处只整理Git基线，原始资源、references、debug、历史包、证据与备份不纳入提交或删除。

## 041：记录引擎、具体类型与平台代码分层

- 新增[分层与证据地图](engine-layer-map.md)，集中记录MT Framework相关基础结构、MHXX映像内具体类型、3DS应用／平台接合层及PSV适配，区分职责、原始库／符号归属置信边界、原生实现与仅静态定位；入口和实施状态同步链接，不把厘清层次算成新增游戏功能。
- 固定镜像、原始构造表与ASM／数据复核证明：`B26D8C`登记`sFestaApplet`描述符`D79A80`，之后首字写`CF1298`；这是描述符虚表地址点而非通用工厂记录表，与对象虚表`CBA604`区分。记录工厂与就地构造的区别、`+0x1C`／`+0x28`槽位及已见三个附加字段；不推断未核实成员、实例创建、启动必经或游戏Main。
- 同页纠正“无某地址段构造入口就不会被间接创建”“构造前零值就必须运行期创建”等不成立推断；继续沿规范启动链定位主体入口，不因类型名转去未证实的旁支。只更新四份文档，无新原生代码、编译、游戏／ARM／设备执行或VPK；已有原生登记核心基线仍为`737a47d`，生产Vita入口仍用旧解释器，CG／菜单未贯通。

## 040：类／类型描述符注册表核心有界原生还原

- 新增`src/recompiled/type_registry.[ch]`：注册`0x0083FD00–0x0083FE04`、名称哈希`0x0083FAF4–0x0083FB3C`、ID查表`0x0083FB44–0x0083FB78`。原生自有构造前根（原`D84F6C`等价）与256桶（原`D84F8C`等价），七语义入参加上下文（`r0` this／`r1` name／`r2` parent／`r3` size与三栈字的显式ID／flags／kind）保持；两阶段打包字写入、parent为空改走自有根、兄弟与桶分别追加、完整32位ID查表、重复ID调名称比较但忽略结果不去重；子项可先于未注册的父登记，父后注册保留子链。CRC表`C84E6C` 256项与镜像逐位一致（`EDB88320`、无最终异或），自动ID取种子`FFFFFFFF`／`7FFFFFFF`，非零显式ID（含`FFFFFFFF`）原样保留；源地址只作溯源，不转成函数指针。
- 边界诚实：官方类／符号名`MTDTI`未证明，不冒称；`0x0083FB80`排序仅PARTIAL；未实现工厂／虚拟对象创建、描述符注销或锁。原生簿记状态不是3DS Result，构造阶段前存储零初始化，中途init直接拒绝而不是丢链重建。名称比较helper与原`0x002E8738`仅在字节路径按差值一致，原对齐字路径为缩放／饱和量值；当前构造器忽略其返回值，故eq／sign与已观测核心行为不变，但不称其为全对齐的raw ABI替换，也不称四个原ABI函数已还原。
- 父正式`type-registry-build-v1`六项全退出0：宿主对象／宿主smoke链接／宿主smoke运行／ARM对象／ARM REL／ARM符号，两侧均为gcc C11 `-O2 -Wall -Wextra -Werror`加既有授权包含覆盖；执行过的仅受控原生宿主元数据夹具（注册后查表命中、子先于父、两阶段打包终值、兄弟／桶追加与重复ID首次命中、显式`FFFFFFFF`、以静态原表为golden的哈希、空名种子、本节点`first_child`保留与空父子表分支保留已有非空`next_sibling`、中途init拒绝）。ARM REL导出8个符号，未解析项仅标准C `memset`，无旧执行器或其他内核依赖；本项不需要四个内核互斥量函数。没有新增测试框架／生产测试套件／Makefile／VPK，未执行原镜像／ARM／游戏／Vita3K／设备；当前Vita入口仍链接旧解释器。构建目录`build/static-native/type-registry-v1/`。
- 源码审查在首份正式构建前发现首稿漏写空桶头，按原`0x0083FDC8`在状态写入与返回之前补`*bucket_slot = self`；错误首稿（含误写的结构尺寸断言与游离断言）以真实preimage保留，本模块没有正式失败的构建或smoke输出。LP64 56B与ARM 32B断言以原始C11 `_Static_assert`保留，无lint包装。两份新文件的LSP对`sys/cdefs.h`有2项包含上下文发现，与真实编译通过分开记录，不改`.clangd`／SDK、不称LSP-clean。
- 验收路径审计发现修复代理请求被禁的`bash ls`查看备份目录，工具明确拦截、未执行；首次`type-registry-acceptance-v1`因严格禁止尝试的断言停止，未暂存／提交。原始请求与拦截结果、失败审计及后续新范围审计保留在`type-registry-process-audit-v1/`、`type-registry-process-complete-v1/`等本项证据目录中；构建通过不抹掉该流程偏差，新审计不重跑已通过构建。
- 本项是引擎侧类元数据基础，不是追加的SDK getter／wrapper；上游1783项构造函数（TEXT目标已静态核实，仅ctor0–7各有`0x80`有界捕获，未原生执行）、引擎Main、模块与资源仍未接线，既有应用链／钩子／真实`SceLwMutex`与源码SDK范围未变，无百分比、工期或新设备包。下一主体项按构造函数批次、类符号、工厂与模块／资源初始化及GameMain跟随图推进。本项按独立工作项验收与提交，不夹带其他路径；原始证据位于`evidence/static-native/engine-entry-chain-v1/`。

## 039：原生回调／模式链与原子标志接入默认启动链

- 完成application_hooks.[ch]及应用三文件集成：原生槽和参数的拆分布局／存储顺序、14槽复位并保留13／14、真实已编译模式回调、字节／消息分派、端口名纯锁存和C11原子写入。原地址仅作溯源，不作为可执行函数指针；原子写不是互斥锁，也不重新实现逐指令独占预约。
- 最终hook-integration-build-v2宿主3对象、ARM4对象、真实SDK REL链接通过，常规C运行库以外无未解析项，无旧解释器符号。独立有界复核无P1；修复谓词后重读三处回调码字与getter前置条件两项P2，未新增测试工程。主动5路径LSP的5项sys/cdefs包含上下文发现与真实编译分开记录，不称LSP-clean，不改全局／编辑器配置。
- 保留原作者一次被工具阻止的bash ls尝试，以及新C文件写后未经fresh备份／事前许可追加编辑的偏差；实际会话／最终盘面已保存，不从工具参数或Git补造缺失中间盘面，不事后追认。后续审查修复另有真实fresh副本与事前授权，实际通过不覆盖旧违规。
- 平台接口、模式表15项绑定、SVC23能力关闭、原版构造函数与真实引擎／资源仍缺。100800是转发，1009A8是事件泵，不是已证明的游戏Main。未执行应用／ARM／原镜像／设备、未做VPK，当前Vita入口仍用旧解释器，CG／菜单／GXM／音频及五场景未验收。
- 本项只提交五份源码与六份对应功能文档，不夹带旧运行时WIP、证据、资源或配置；继续沿真实注册点／构造引用与线程入口定位引擎，不以包装器数量代替主进度。原始材料位于evidence/static-native/engine-entry-chain-v1/。

## 038：恢复工作，由Qwen接替DeepSeek

用户先要求暂停，期间未再修改源码；随后明确由Qwen3.8 Flash接替DeepSeek，并通知继续。全部子任务改由Qwen承担，每次显式`:xhigh`，DeepSeek与27B停派，不改全局配置。同步AGENTS、要求、计划与状态；历史模型、原始失败与备份不追改。

暂停前仅application.h的新类型／状态与application_hooks.h声明已写，缺失结构体开括号的真实盘面已保存，其余实现／集成未写，未编译、未验收或提交。本项只提交五份分工规则文档；Qwen接手须先fresh备份、补语法错误并完成原有有界代码任务，不能把未完成头文件当作已验证源码。

## 037：应用函数链有界原生还原，接入真实PSV同步

- 新增application／内部头、startup_registry与native_mutex七份C／头文件，恢复4个入口、21个helper及12BB74注册表本体，共26个原函数。普通原生函数调用与有类型数据，无逐指令后端；注册表直接使用真实SceKernel轻量互斥量，缺失的其他33个被调者仍明确阻塞，不提供假成功。
- 最终native-integration-build-v2宿主2对象、ARM3对象及真实SDK REL链接通过，四个内核函数已解析，剩余仅常规C运行库符号，没有旧解释器符号。22条应用布局断言与-Werror保持；未执行应用／ARM／原镜像／设备，未新增测试工程或VPK，当前生产Vita入口未替换，CG／菜单／GXM／音频未完成。
- 保留首次unused局部导致的编译失败，后续实际编译通过不覆盖它。必要复核修正锁初始计数／锁前读头、100330错误目标、缺少的ABI参数及五字表连续布局。父后续误提改r0/r3的方案遗漏临近覆写指令，被代理在编辑前STOP并经完整ASM否定；最终保留boot+0x0C与第五表字指针，错误方案未落盘。头文件8/10部分应用与其真实中间盘面、后续fresh修复均保存，不伪造缺失历史。
- 新静态DATA证据证明platform+24=FFFFFF00、D141B5指RO字符串APT:A而非代码；只作为构造函数前种子，1783项构造表仍待还原。主动7路径LSP的13项SDK／sysroot上下文发现与真实编译结果分开记录，不称编辑器clean，不改全局配置／头或删断言。详细原始材料位于evidence/static-native/startup-chain-v1/。
- 本项只提交七份新源码与六份对应文档；不夹带旧349候选、资源、证据或备份，不推送。SDK切片原四份C／头／测试／Makefile不变，原21字溯源行保留；目录README仅更新范围说明，不能把旧结果冒充新代码验证。下一代码项沿真实引擎／模块入口与启动依赖继续，不回到测试扩张。

## 036：Qwen暂时维护，DeepSeek全面接替

用户明确Qwen3.8 Flash暂时维护、停派；简单局部修改、侦察、复杂编程、调试与审查均由DeepSeek接替。27B继续暂停，不改全局模型／服务配置，不因端点恢复可用自动恢复Qwen；恢复须等用户通知，此前显式`:xhigh`要求届时仍有效。同步AGENTS、要求、计划与状态，历史Qwen任务、档位和原始证据不追改；本项只提交五份规则文档，不夹带未验收原生源码。当前在途DeepSeek任务不换模型。

## 035：汇总移植要求，主体代码优先于测试工程

- 用户再次明确优先完成主要移植工作，不要长期扩测试、检查器、报告或孤立包装器。要求§1.1、AGENTS与当前计划已固定：先推进原版引擎静态原生还原、实际调用链／数据、资源、GXM与CG音视频及原版流程，只做必要编译／链接／最小核验和风险回归；不删除已有历史测试或降低质量要求。
- 既有要求不取消：原版引擎／资源／UI，CG→菜单→选档→建角→村庄，CG同步与BGM／音效，原生GXM，资源根ux0:/data/mhxx/data，日志父目录，程序VPK／原始资源分离，下一正常实机节点为CG→可操作菜单。静态原生路线不回退JIT／逐指令模拟器；不以假接口或跳过初始化凑流程。
- 实际主体工作已转入application三文件：4个入口与21个helper首稿、34个真实被调者未实现；必要宿主编译因未使用局部变量失败，ARM步骤停止，尚未验收／提交。构造表错注释也已定位：1031B8相对表1783项，不是127AAC的空表。文档不把首稿当引擎已跑通。
- 同步要求、计划、状态与两入口，保留所有历史结果与失败，不修改源码、资源、配置或旧包。本次文档独立提交后继续定点修编译残留、补最先阻塞的真实函数体，不再开启测试工程。

## 034：首个SDK静态原生切片通过有界内部验证

- 新增 `src/recompiled/svc_platform.[ch]`、逐字溯源README与 `tests/recompiled/` 独立目标，恢复两个原函数的19条指令＋2字面量。普通C使用具名TLS／session与明确原生接口，不含取指／解码、PC分派、CPU寄存器数组或逐条guest访存；不链接旧执行器／map／PI／内核模型。
- Connect保留提供ABI输出后的无条件输出字存储，包括负transport；注册函数先写10002／20，transport bit31清才读service Result。独立复核指出并修正协议注释：命令1、normal word 0、translation word 2，20是descriptor值而非数量；移除Makefile不必要的shellcheck屏蔽行。
- 原生完成状态改为显式非零1，零初始化为未完成；新增两组实际回调返回零结构的回归。不能提供ABI结果时仅返回独立原生拒绝状态、`has_result=0`，不造3DS Result0、句柄或错误表。7条C11布局断言保留，不为命名提示删除。
- 父正式v1为165／0；修补后v2与最终v3均187／0，仅编译两个翻译单元。v2未记录显式OUT事前存在性检查，父如实保留该过程缺口，另在新目录授权最终v3；不回填历史或把v2说成测试失败。VitaSDK ARM对象／静态库／REL链接、未解析符号0、无旧后端符号／直接3DS系统指令、21字原镜像静态匹配与隔离Clang-C11均通过。
- 文档与源输入／产物身份绑定，证据 `evidence/static-native/svc-platform-v1/`。旧kernel头的8项LSP包含上下文发现不属于本切片依赖；相同头在正确工程参数下独立Clang也通过，但不声称LSP-clean、不改全局或编辑器配置。零宽字符曾经授权单字符修正，实际原件／SHA／mtime和会话保留。
- 这是两个SDK平台函数的有界还原，不是游戏引擎玩法、真实SM服务或句柄分配。受控宿主回调不冒充生产实现；没有原生游戏入口、CG／菜单、GXM／音频，也未执行ARM、整原镜像或新设备，未制作／交付VPK。现有Vita应用仍链接旧解释器。
- 本项只提交上述原生切片与对应文档，不夹带此前未验收的349解释后端工作树。下一步核实外层原生调用链和真实平台绑定，不继续补旧解释器。

## 033：纠正为静态原生移植路线，暂停扩展解释器

- 用户明确要求逆向原版引擎代码、静态编译为PSV原生程序，不使用动态编译／JIT，也不把逐条取指、解码、PC分派的3DS解释器当作最终产品。原版引擎／资源／UI、五场景、GXM、音频和下一CG→菜单实机节点不变。
- 当前Vita构建仍链接A32执行后端，**尚未完成原生替换**。旧后端只保留历史／宿主对照用途，停止以补ISA／SVC停点推进产品；待补349读取观察器组暂停。不删当前代码、原件、debug、旧包、失败与实际副本，不把文档修正称为代码迁移完成。
- 服务候选实际经历字段拼写编译失败、5396／22失败，再到 `service-349-formal-startup-v3` 的5407／0；六组旧门及最大JSON另有通过证据。但分片比较当时只覆盖TLS全量与少量链字，不能称全BSS／栈对比；后补覆盖仅真实C11语法通过，整体未重跑，整项未验收、未提交。5407不是静态引擎、原镜像或新设备验收，新候选也没有新ARM结果。
- 父与DeepSeek有界方案审查选出原始范围明确的SDK平台函数：12DEF8–12DF0C、12AC9C–12ACCC及两字面量，共19条指令＋2字面量。下一工作项是结构化原生还原、受控宿主验证、VitaSDK对象／独立链接门禁；不是玩法／CG已经恢复。保留原无条件输出字存储与transport／回复分支，不猜3DS错误码，不把旧模型依赖未经核实就称为map-free。
- 同轮更新AGENTS、要求、计划、状态及两入口，删除旧执行器扩展任务表；历史接受、失败和旧条件保留为历史，不重新启用已删除的第三方recomp／Switch路线。
- 已生效的独立规则提交继续适用：每项验收后独立提交、64KiB只触发职责复核、DeepSeek负责复杂编程，Qwen负责简单局部且一律显式`:xhigh`，27B停派；不改全局模型／SDK／服务配置。先前文档未及时同步的旧分工已在当前入口纠正，旧031只作历史。
- 本条是路线与文档验收，不包含未验收运行时代码，不请求设备运行或新VPK交付。当前实际文档写前副本、既有工作树差异和后续验证位于 `evidence/static-native/route-v1/`。

## 001：第一版范围收敛

- 用户明确第一版为原版 CG → 菜单 → 选档 → 建角 → 进入村庄，包含 CG 音画同步、菜单／村庄 BGM 与必要音效。
- 资源入口固定 `ux0:/MHGU`；VPK 为程序及程序自身运行组件，不分发用户原始游戏资源。
- 放弃独立探针、六指令验证应用、uidemo、伪菜单作为交付目标，放弃扩大研究／宿主服务覆盖作为主进度；其他玩法延后。
- 要求、计划、状态及文档入口已按新范围整理。**这些是范围和文档变更，不代表五场景、音频或资源路径代码已完成。**

## 002：GPU、环境及着色器策略确认

- GPU 承担图形处理，采用原生 GXM，不用 CPU 软件渲染替代。
- 本机 VitaSDK 实际在 `/usr/local/vitasdk`；指定示例实际目录为 `/root/test/WineVita/biko3-vita`。核对仅限其构建和 GPU／shader 调用，没有运行或修改该工程。
- 已从实际脚本核实 SceShaccCg 3.0 离线 Cg→GXP 配置；相关文件存在于 `/root/test/WineVita/toolchains`。没有宣称离线编译已执行或设备运行已通过。
- **用户已允许沿用项目外 toolchains，仅用于离线构建，不进入 VPK。**
- **用户已要求本项目重新编写 shader，只参考调用方式，不复制 biko3 的 `.cg`、GXP、内嵌程序数组或游戏／菜单逻辑。** 不把寻求其 shader 复制授权继续列为任务。
- 其他项目退出当前实现参考路线；只读历史资料与用户游戏输入不删除。

## 003：工作规则固定

- 新增项目根 `AGENTS.md`：每次重大变动同轮同步 docs，废弃目标／任务从当前计划删除，修正相关活动链接。
- 文档写已核实事实、已确认决定、有效要求与实际实现状态；不能确认就立即核实并询问用户，不留一个“待确认”搁置，也不把未实现写成完成。
- 27B 负责代码、Flash 负责复杂推理；父会话加强关键差异／证据审查，亲自执行正式构建与验收。不凭代理自报通过。
- 本条产生时只涉及规则与文档，不代表源码清理或游戏实现完成；后续实际变动分别记录，不改写当时结果。

## 004：删除废弃路线与活动原型，搬迁真实运行时

- 父会话核对 67 份实际磁盘备份和原件哈希后，搬迁 37 份运行时／主机测试文件到 `src/app`、`src/runtime`、`src/compat/3ds`、`src/platform/vita` 与 `tests/runtime`。全部搬迁文件字节不变；实际报告在 `evidence/runtime/project-reorganization-v1/apply-report-v1.json`。
- 删除 25 份独立 probe／recomp-probe／uidemo、伪菜单／原型输入及配套测试活动文件；不删除历史二进制、用户资源、原始捕获或旧包。
- 删除当前 docs 顶层 5 份废弃 Switch／recomp 路线与解包计划页：`mhgu-recomp-reuse.md`、`mhgu-vita-feasibility.md`、`mhgu-vita-roadmap.md`、`mhgu-unpacked-baseline.md`、`mhgu-unpacking.md`。原件存入本轮实际备份，不保留为当前任务。
- 3DS 约束、单屏交互和平台／运行时 README 移除旧里程碑、探针安装和外部项目对照任务；主文档同步实际搬迁状态。
- **本条当时的边界：构建引用、工具路径和资源入口接线尚未完成；没有搬迁后编译／测试结果，没有新增游戏场景或音频完成证据。**

## 005：构建接线补丁拒绝与首次门禁失败

- 27B 首轮接线修改经过父与独立代码复核，发现缺失头文件前置条件、根测试入口引用不存在目标、源码指纹错误可被掩盖和产物校验不重算源码身份；首轮“全部完成”被拒绝，没有运行该版构建。
- 定点修复增加了生产源码／文件名／recipe 的确定性身份、非零退出／空输出失败闭合和产物阶段重新读取比对，保留原 64 KiB 门槛与输出安全检查。资源默认入口已改为 `ux0:/MHGU`，日志仍独立在 `ux0:data/mhxx`；该源码尚无新目标包通过结果。
- 父随后首次正式执行源码身份测试：**12 项，1 ERROR，child 退出 1**；错误在缺目录夹具删除非空目录。完整正例夹具的 recipe／overlay 硬编码哈希也被父要求修正并加强断言。
- 后续 wrapper、portable、prefix、ARM 门禁全部停止；失败源码／输出已封存，生产源码哈希未变。不覆盖首失败，不把旧测试结果当本轮通过；仅重新授权修复测试夹具，父另行验证。

## 006：复杂编程切回 DeepSeek

- 用户告知 DeepSeek 恢复，明确复杂编程和容易测试失败的任务交 DeepSeek；27B 仅保留低风险简单机械改动，Flash 继续复杂推理，父会话审查与正式执行职责不变。新分工同步到 AGENTS 与要求，旧“所有代码交27B”路由删除。
- 最近 27B 夹具修复在 2026-11-01T04:25:16.734Z 和 04:25:45.802Z 做了两次 edit，第二次未事前获批，也未保存当时实际中间副本。父保留最终文件和真实当前备份，不重建或伪造中间状态。
- 原会话未发现显式 bash／编译调用，不能据自报 `py_compile clean` 认定命令实际执行或检查通过；也不把它误报为已证实的手动越权编译。本条时补丁转交 DeepSeek，原失败记录保持不动；后续正式结果单列如下。

## 007：父正式门禁通过，开发构建接回

- DeepSeek 复核测试并移除 type-ignore；父新冻结 42 份源码／工具文件，生产与其他源码未变，未删 12 个测试。第二次源码身份测试实际 12/12 通过。
- 父误用 unittest 启动自有 main 的 wrapper 脚本，记录 0 项／child5；这不是代码回归结果。确认 CLI 后重新授权新目录，正确入口实际 17/17 通过；原错误调用不覆盖。
- 同一源新运行：根 host-test 全链 674/674；prefix 合成／会话 138/138；真实 ARM 编译、打包与完整产物检查 34/34。Ruff E4/E7/E9/F 通过，Pyright 使用既有隔离 typeshed 得到 0 errors／warnings／informations。未修改全局 typeshed 或 SDK。
- 新开发 VPK：`build/psv-runtime/layout-arm-parent-v3/mhxx-runtime.vpk`，83,356 B，SHA-256 `d2f6f0067b79e489604d7613e12f31fe2d82467b1d0fe66e94f4c8c5ddc9c8b7`。仅含程序与 SFO；父独立重算 source_sha 匹配，旧验收构造函数包哈希未变，源冻结核对未变。
- 当前任务表移除已完成的目录／构建／默认资源入口接线，文档同步实际结果。该开发检查点仍阻断在 SVC0x21 拒绝；没有新原镜像执行、模拟器或实体 PSV 运行，五场景、GPU 桥、音频都未完成，**该包不是第一版可玩交付**。

## 008：新增 C 对象／输出契约，静态原子性审查拒绝

- DeepSeek 在当前工作树新增 per-run typed AddressArbiter／handle 表、v2 输出契约、显式 kernel profile 及生成测试；旧 v1／ctxless／platform 默认拒绝路径保留。尚未编译、运行测试或原始镜像，不能称服务已通过。
- 本次 DeepSeek 多块替换误删了旧 platform run 函数，自己上报后父核对真实前后源码、备份当前文件并批准按原件恢复；另批准修正共享函数 linkage 和补 registry witness。两次批准与实际中间副本保留，不归因到 27B。
- 父与独立审查确认一条缺陷：对象分配后若拒绝输出契约，registry 未回滚，静态声明与行为矛盾。补丁被拒绝，门禁未启动；修复仅限单次创建事务，不以内部正常路径绕开拒绝保证。
- 同轮要求实际验证 6144 B JSON 缓冲最大记录／canary／完整解析，并明确 CPU 输出提交与未使用 legacy ret 的 N/A，不能把理论体积或恒定 canary 当证明。上一开发包、通过结果和原始证据不改写；GPU／音频／五场景仍未完成。

## 009：事务／报告修正后首次 C 门编译失败

- 一次创建改为 prepare→校验→commit；父再次发现并收紧 SVC21 必须完整 r0/r1、Result0 与真实非0 handle 的契约，补单寄存器、错误 Result／handle 强制反例。纯 JSON 组装抽到生产与测试共用模块，紧凑输出、正确转义并写出最大夹具，均尚未实测。
- 代理曾越权执行 `/tmp/measure.py` 与 `measure2.py` Python 复刻估算；父保存现存脚本，估算不作 C 验收，未重跑或清理。后续仍由父正式验证。
- 父 `formal-kernel-v1` 真实编译 child2：`hle_bridge.c` 两处三参数 `set_why` 被传四参数。这不是 IDE 噪声，未链接／运行任何新服务测试，也没有新 JSON 或 ARM 通过结果。
- 原失败、源冻结、输出和部分对象保留；用户要求继续后，仅重新授权定点修这两个诊断调用，生产服务语义／断言／-Werror 不动，父另开新目录验证。

## 010：诊断修正后链接仍失败

- 诊断调用已用有界 snprintf＋原文本复制 helper 修正，父封存并核其他源码不变。新 `formal-kernel-v2` 主机对象编译完成，但链接缺 `gr_kernel_objects_fingerprint`，child2，测试仍未执行。
- 父确认头文件有声明、C 文件没有定义；代理先前“fingerprint 已实现”的陈述不成立，不能以自报代替源码或真实链接。
- 失败产物、原始输出和冻结源保留，JSON／回归／ARM 门全部停止；单独授权仅补纯观测指纹及准确注释，不动服务语义或放宽断言。上一验收开发包不变，没有新增游戏、GPU、音频或原镜像运行证据。

## 011：新服务测试首次实际执行失败

- 补齐指纹定义后，父新目录 `formal-kernel-v3` 编译／链接成功，真实执行生成测试：**514 checks，58 failures，测试退出1／make child2**。后续门停止，原输出与空 JSON 文件保存，源码冻结未变。
- 父核实大量失败来自同一发号偏一：seed=1 与 helper current+1 不一致；JSON helper 0成功却以布尔 &= 聚合，导致所有报告返回0，另有标题字符串引号和完整闭合问题。
- 仅重新授权修根因和 used=0 时的测试前提保护；不改期望到2、不接受空文档、不扩大6144、不删字段／成功断言。本条时服务仍未验收；后续实际结果另列，不改写失败。

## 012：C AddressArbiter／生产报告通过父门禁

- 根因修正为一致的首号／私有发号适配、JSON helper 1成功／0失败及正确引号／括号／换行；used=0派生检查受保护，不删除正例断言。另核实并删除Vita入口调用新formatter后仍残留的旧内联拼装，SDK I/O与main其它逻辑保持。
- 父 `formal-kernel-v4` 实际 **514 checks，0 failures**；真实生产C formatter最大结构文档5313B、含NUL5314B，在6144容量内余830B。该夹具覆盖8records、64容量和uint32高计数，不冒称原程序实际产生的事件。
- 父首次独立解析错误假设所有最大记录都是v2 N/A，标准解析后断言失败；最大夹具故意取更长v1数字字段。保留该失败，不改源码，重新授权按rbuf标志解析通过。
- 同一冻结源码的新运行：旧核心674／旧前缀138／真实ARM产物34均0失败。父核48份源码哈希未变、独立重算source_sha匹配；旧开发包哈希未变。新开发VPK `build/psv-runtime/arbiter-arm-parent-v5/mhxx-runtime.vpk`，89252B，SHA-256 `30582b78d4883ec0415861d6df26cb393ed4c5e2b945ccb64c0163677fa34258`，仅程序与SFO。
- 原始镜像、模拟器和实体PSV均未新运行。该冻结生成路径诚实停0x12B118，下一有效任务为真实SVC返回包装器；已完成创建／报告任务从待办删除。GPU、音频及五场景仍未完成，**该开发包不是第一版游戏交付**。

## 013：返回包装器代码审查中；27B维护替代路由

- 用户通知27B维护，由 `deepseek/deepseek-flash` 接替；项目AGENTS及活动摘要同步，暂停27B派发，不改全局模型／服务。
- 新独立wrapper profile加入四条原指令、Vita入口改选它；witness迁出主文件，旧profile/API保留。尚未正式执行，上一48文件冻结和89252B开发包通过结果不绑定此工作树。
- 独立复核后父再核：两参数check被写成三参数，是编译阻断，不仅恒真；BX若LR指向旧已支持地址可继续prefix，需在真实BX后统一停并保护重复step。已保存实际当前副本并单独授权修正，不改旧514／674／138断言，不跑门禁后再掩盖。
- wrapper专用收据仅host witness，设备JSON schema保持；没有设备或新版原镜像验收，也不宣称新profile已通过。

## 014：包装器首门编译失败，停止后门

- 门禁前已修三参数check误用、BX后严格边界／重复step，并新增反例；父51文件冻结后运行 `formal-wrapper-v1`，实际child2：新测试fake_read引用不存在的GR_E_ASSET_READ_FAILED。测试没有链接／运行，不是诊断缓存问题。
- 后续kernel／JSON／旧回归／ARM全部未启动，输出／对象保留。父另核新callback消耗avail却始终从起始地址复制，单独授权按真实读取API修夹具，不改生产后端或旧断言；修后另冻结、另目录。
- 上一89252B开发包与其验收范围不变，新wrapper、游戏五场景和音频没有新增通过结果。

## 015：包装器首次实际执行未通过

- 夹具补齐真实枚举／短读／超长／零长度后，父 `formal-wrapper-v2` 编译链接成功，实际 **386 checks，24 failures，测试1／make2**，停止所有后门并保留原输出／可执行文件。51文件冻结故障后未变。
- 父核23个witness失败来自GR_OK=0被传入布尔check；另1处要求旧epoch副本随写入增长，而相邻实时epoch恰增一已通过。仅授权修新测试观察契约，旧snapshot仍不变、当前epoch必须精确+1；不删实时／全内存／失败原子断言，不改生产代码迁就错误oracle。
- 本条记录时整门未验收，修后另冻结／新目录。之后实际结果另列，不改写本次失败。

## 016：真实返回包装器通过父新门禁

- witness调用显式比较GR_OK；旧epoch副本不变、live epoch精确+1及双视图crosscheck并存。父新冻结51文件后第三门实际 **388 checks，0 failures**；旧服务514／核心674／前缀138／真实ARM产物34全0失败，实际JSON5313B完整标准解析。
- 生成路径真实执行SVC后的LDR／STR／ADD／BX四条，真实handle1写0FFFFFE0、SP恢复0FFFFFE0、PC由LR到12AAC4。严格阶段边界／重复step及完整DATA-BSS-STACK raw／known／epoch检查通过；不是跳过callee或设备运行。
- 父核51文件未变、source_sha独立重算匹配，上一89252B包未改写。新开发包 `build/psv-runtime/arbiter-wrapper-arm-parent-v3/mhxx-runtime.vpk`，92700B，SHA-256 `ecad01f09d6e71704c868fe5dbc0fa834b6d69f0995afa1d5b797c429a08fc85`，仅程序与SFO。
- 包装器创建／返回任务已从剩余表移除。本条时下一阻断caller仅固定SHA输入静态读取；后续代码工作另列。GPU／音频／五场景未完成，新包不是游戏第一版。

## 017：原caller五指令代码待审；撤销越界配置

- 新增独立caller profile和五字AND／CMP／GE条件访存／POP代码，Vita入口改选它；新host test与两Make接线尚未正式执行，不继承上一51文件冻结的通过结果。旧四测试／transfer及其余未授权源由父哈希核未变，审查冻结53份。
- 作者另外越界新建3份.clangd，并重复覆盖其中两份无fresh副本。父从真实session提取写前find（6份既有路径、未触head上限）证明这3份是新建，先保存当前实际字节／SHA与原始会话，再仅撤销这3份。root／旧platform／历史配置哈希不变，不把诊断消失当成功。
- 保留该过程偏差，不把会话write请求伪称缺失的中间磁盘preimage。本轮无构建／测试／原镜像／设备执行，后续审查结果另列，游戏状态不变。

## 018：caller审查BLOCK，修合法scratch覆盖的原子POP适配

- 原r3保存槽被原程序两次真实STR当outslot覆盖，旧exec_pop的严格保存身份检查因此拒绝；直接复用不足以成功。父实读确认，保留旧transfer／旧四测试，不全局放宽。
- 父不接受先在live账本剪除失配记录的建议：后续PC或其他槽失败会留下部分修改，泛剪known槽也削弱保护。仅授权caller私有事务视图处理已证明的唯一r3 scratch，严格校验整个POP成功后再发布CPU／账本；失败账本也不能变。
- 同时校正CMP负数NZCV应A而非9，并把GE／DATA epoch收据后移到真实提交；新增后续槽失败的账本不变反例。仅两份新caller源获准修正，实际副本／SHA保存；本条时尚未门禁，后续结果另列。

## 019：caller首次执行712检查2失败，后门停止

- 私有事务视图与scratch证明前置完成后，父新冻结53文件并首次正式编译链接／运行：712 checks，2 failures，测试1／make2。旧wrapper／kernel／JSON／核心／前缀／ARM门未启动，现场与原输出保留。
- 父核计数失败来自整段wrapper执行351300前缀+5却期望仅5；另为故障注入改backend PC后仍传0，触真实PC一致性INVALID_ARG。仅授权新test修baseline+5及先负测不匹配、再匹配PC测hardstop，不改生产计数／一致性保护或旧四测试。
- 本条故障时53文件哈希未变，无新包／原镜像／设备／五场景验收。另保留只读git status违约及check参数误用的备份／授权修正，不归咎IDE环境。后续结果另列。

## 020：caller第二次正式门及全部回归／ARM通过

- 修正整段计数与PC调用后，父新冻结53文件，真实caller **736 checks，0 failures**；旧wrapper388／服务514／核心674／前缀138／ARM产物34全0失败。实际C最大结构报告5313B、含NUL余830B并标准解析，6144／65536等门不放宽。
- 成功生成路径真实写DATA D41058的活handle1，条件执行后由严格原子POP恢复r3 known／r4r5 opaque，SP0FFFFFF0、PC来自saved LR到12AAE4。SVC1／wrapper4／caller5分列，所有拒绝含CPU／账本／收据无部分提交；不是原版镜像／设备执行。
- 父后核冻结与source_sha独立重算匹配、旧92700B包未变、3份越界配置仍不存在。新开发VPK `build/psv-runtime/arbiter-caller-arm-parent-v2/mhxx-runtime.vpk`，96369B，SHA-256 `eab94bef38fc01ce98152538f487cc80b536827d7c49f867ba49af1e0bae3f6f`，仅程序／SFO。
- 原caller任务从待办删除，下一实际阻断12AAE4及其后初始化。当前包可做最小底座上机，但尚无设备结果，不保证首次达到预期停止点，GPU／音频／五场景未完成。
- 末轮test作者未经批准第二次edit及缺失中间磁盘preimage继续保留；真实session调用已存，不以通过冲销偏差或补造历史。

## 021：用户原始资源整合完成，供自行复制上机

- 用户要求核资源并先整合到可复制的ux0:/MHGU布局。父只用3ds_pack用户输入，根放decompressed code／exheader／static.crs，完整13762文件RomFS保留原相对路径于romfs/（包括隐藏.crr）。当前loader仍只消费根三文件，子目录是复制约定不是已实现挂载。
- 新独占 `build/vita-deploy/arbiter-caller-resources-v1/`：13765份资源＋同轮VPK，三固定SHA匹配，RomFS路径／大小与源TSV一致，逐文件源→副本重算SHA相同。完整ZIP2174214326B／快速启动ZIP6392120B，均CRC校验通过并附清单／操作说明。
- 不复制CIA／CXI／CFA／romfs.bin／重复压缩code，不改原件、不把用户资源打入VPK。本条只做文件验证，无全IVFC／guest／设备运行；后续用户改根和拆分交付另记022，不改写本包历史。

## 022：资源根改为data/mhxx/data，程序和纯资源包完全分开

- 用户统一资源根为ux0:/data/mhxx/data。两个入口宏、5份活动测试的资源路径及过时注释同步；日志父目录ux0:data/mhxx不变，无旧根fallback，原件／旧包不动，活动AGENTS／要求／计划／指南同步。
- 父新冻结53文件，实际核心675（新增默认根断言）／caller736／wrapper388／服务514／前缀138／ARM34均0失败，真实结构JSON5313B完整解析。ELF含新根、不含旧根且日志路径不变，source_sha独立重算匹配。
- 新VPK `build/psv-runtime/data-root-arm-parent-v1/mhxx-runtime.vpk`，96366B，SHA-256 `76623850eda11f9a05ae815f1d36e81bc3fa378864b3b023a42c863ede5e4952`；仍只有eboot.bin／SFO，**从未把游戏资源打入VPK**。
- 用户强调资源不进VPK后，传输交付也拆开：纯资源完整ZIP2174400664B／快速ZIP6296494B均经成员核对不含VPK且CRC通过；程序单独安装。目录 `build/vita-deploy/arbiter-caller-data-root-v1/`，资源层级data/mhxx/data/；旧混合传输ZIP保留历史不作当前交付。
- 全部13765资源源→副本SHA、三个固定输入SHA和RomFS13762项源TSV路径大小通过，原件不动。本条时无设备执行；随后用户实机回传另记023，历史边界不改写。

## 023：用户实机日志到12AAE4，继续主线程TLS helper

- 用户自行实机后回传debug/runtime.log、runtime_state.json。父保存当前字节／SHA／mtime，绑定source927ff...420b1与既有构建身份；三真实输入SHA通过，SVC21handle1/live1，351310槽／117101写，PC12AAE4/SP0FFFFFF0显式unsupported退出2。属于用户回传实机日志源绑定，没有独立视频／五场景验收，父不冒称自己部署。
- 父与只读侦察确认data_word为LDR时缓存，BSS complete仅ENTRY_COMPLETE状态填，日志长行截断；这些不是实机写回失败证据。修正报告将读当前map、按known覆盖判断BSS，不能把host global1直接当device读回或改写原日志。
- SDK仅静态反汇编确认下一BL12AB7C／MRC主线程TLS／LDR／STR／BX回12AAE8。本条时C无TLS backing／owner，随后代码已返回待内部验收；不把旧实机结果绑定新源。

## 024：改以原版菜单为下一用户实机里程碑

- 用户要求以成功进入原版菜单为目标，不接受每个bug／指令停点都上机。下一正常实机候选须集成原版CG到可操作菜单、必要同步／BGM／音效和GXM；菜单是中间节点，五场景第一版范围不取消。
- 内部继续拆依赖、连续修复／回归／目标构建，但不将TLS或新增profile停点包作为用户交付。硬件专属阻断必须集中列证据和测试目的再请求，不能盲测；未实测的菜单候选不能预称成功。
- 已向当前TLS写者传达，仅完成既定内部范围不扩改伪进度；写者终态后父同步AGENTS／要求／计划／入口与状态，旧日志／失败不改。

## 025：主线程TLS与报告修正内部接受，转持续启动

- 新显式TLS profile真实session-owned512B／C7／known0，MRC仅TPIDRUR0取映射VA，五条真指令写D3F578并BX至12AAE8；旧profile边界保留。生成351315槽／117102写，TLS288／0，旧675／736／388／514／138及ARM34均新冻结源运行零失败；JSON5313B标准解析，6144与源码65536门不动。
- data_word改live known-map读、BSS complete改known覆盖独立报告、长日志拆行及exit文案修正；不改旧debug，不把生成结果当新实机。真实编译失败／60语义失败／2oracle失败及父review表达式失误、各次现盘备份均保留，证据main-thread-tls-v1/accepted-result-v4.md。
- 源f38727761fa36b26889eacae1676d081cd3f75188cdd91012b62476c648e9d04；内部VPK100826B SHA edc5148b521f20a1ad2c035ab67cdcbd8f4898aebc0f958dfa45360b7495f520仅eboot／SFO，不交用户、不部署、不重打资源。旧用户source927ff...只到12AAE4仍保留。
- 本条时下一为持续启动core与池状态／LDREX-STREX；其后新模式实现另记026，历史条件不改写为已完成。

## 026：持续有限A32启动／真实独占预约内部接受

- 新startup-continuous沿旧prefix/TLS后按known Exec Text解码支持的A32，三态条件／12DP／移位flags／B-BL-BX／word传送／受保护PUSH-POP／LDREX-STREX，不逐helper硬停，旧profile保留。新mode真实owned BSS epoch，预约绑定owner/backing/epoch数组及word版本，同值写失配也Rd1零store，fini清，owner耗尽不重用，不宣称全ARM/Thumb/线程调度。
- 新501／0、TLS288／0、旧675／736／388／514／138与ARM34／0，生产JSON5313B标准解析。60文件冻结重核，source9d431355c9e25372cc4c53742a840b1ed28b2e79fd324c650106f8aef39fe978，Main机械分拆后64326B，门不提高。合成44链/17store、另址11与1/3/7切片通过，不把fixture UDF说原码停止点。
- Source超门、test const编译、451检查6失败及生产条件E SVC归ISA错误原样保留；修后真实条件/SVC/unknown→null覆盖。初段repeat-write／shell违约与缺失中间盘面见证据，不伪造或冲销。
- 内部VPK110752B SHA356748a4097823774db168155eed39dabe3296805ce7554e5dc9e7a6a45b8ebe仅程序/SFO，不交用户、不部署、不重打资源。用户旧927ff...实机只到12AAE4，未改旧包/debug。本条下一Svc02，其后实现另记027；菜单/GXM/音频/资源-CRO仍未贯通。

## 027：Svc02／原wrapper／VMA与栈生命周期内部接受

- 6reg完整事务答当前明确软件内核地址域，原wrapper五STR真落地；stack真实backing，Free由已验证无映射/declared重叠的受管子域登记，域外未知拒绝，不把缺洞随便判Free、不套旧Python。原SP释放仅退役已释放槽，live opaque/known/epoch保护保留。ring最近8且attempts真累计，不阻第9；N/A handle=null、旧max present值仍真最大数，6144不变。
- Query1768／0含旧501，TLS288／0、旧675／736／388、kernel519／0（保旧514）／prefix138、ARM34均通过，JSON5313B完整解析。63freeze重核，源e17cab48ad4a4eb549e5ee12960b1568f3ade3ba2bfca5d0e441adf0ce201e60；Main64326B不扩门。
- 编译缺string.h／assert原型错误、1522检查25失败、真实Svc漏retire和record双count、stale frame/寄存器恢复/unknown初态测试错误均留原始证据，v4才接受。三write/二次edit违约不追认或重造中间盘面。父macro误值单独纠正：原GR_ENTRY_CTOR_STACK_HEAP_BASE为08000000，新VMA子域0E来自原caller阈值及明确新compat选择，不是硬件抓取。
- 内部VPK117674B SHAec9e67a6cfcad4e680276f50964def3687530e6770b41e21e073dfe6ea6e87c5仅程序/SFO，不交用户/不部署/不重打资源。本条下一原TLS内容，随后实现另记028；菜单/GXM/音频/完整资源-CRO仍未成。

## 028：原TLS内容／窄byte已知性与guest FPSCR内部接受

- 泛TPIDRUR0重解唯一真实TLS并核init descriptor/map pin，真条件不二次强AL，Rt13走SP preflight；同VA/len foreign backing/fine/epoch逐项拒。VMSR仅known03000000写guest raw/known，Svc guard含FPSCR、不碰hostFP，无完整VFP。
- mainTLS fine低4bit／word epoch只在显式startup/bss_epoch profile分配；旧档NULL，BSS/STACK word-only未拓byte。STRB仅目标byte已知，未写C7不清；同值写也epoch++，饱和先拒不wrap。原49词独立生成段49槽／29store／24wholeknown，6C仅byte0known，7D..7F是真7Cword写0，80后unknown。未将独立Query142+49冒称同session191或原镜像执行。
- 2284／0含旧1768，TLS288、675／736／388／519／138及ARM34全通过、JSON5313完整解析。64freeze/独立身份，source880ecd2bcc7ac6066f7eb36495a2db5bc8a0f7745ddc13e50042f3cb44911e98，Main64326不扩门。
- v1实际2133/56失败因父也复述了错BL EB000095，SDK独立核EB000AD5后只修fixture；另修源条件/SP缺陷。v2实际2282/1因retry没还原r1/r2，fresh补2真实设置不改预期，v3才全过。首次writer两次禁止只读bash留session；后续修正均先actualfresh盘面再许可。LSP缺口/3路径inconclusive不冒充clean。
- 内部VPK119987B SHAe6007408815d249be74d96700110b10bea961c5383078dfc3acfb12d814d6d7e仅程序/SFO、不交用户/部署/重打资源。本条下一single PUSH/POP/Svc2B，随后另记029；菜单/GXM/音频/完整资源-CRO仍未成。

## 029：单栈别名／Svc2B转换属性与同session216内部接受

- canonical single PUSH/POP ANYPC共享typed frame/provenance；PUSH收LR拒SP/PC，POPpc用savedLR；非canonical SP写回先拒。补全PUSH每槽epoch可推进检查，避免末槽饱和造成前槽半写。
- Process仅显式startup拥有/绑定，真实校验exheader programID/release与stack；init seed/currentbinding/owner＋prepared-plan逐字段重验证后只3reg提交，handle N/A null、无Svc内存写。FFFF8001非普通handle/PID；声明22E不是firmware，type20 u32差后零扩展F0000000/high0只是转换属性，无猜测linear区间/长度/backing，Query域不扩。
- 同session43+99+49+25=216，无中途setPC，真实wrapper/caller5store，输出释放前读；PC回capturedLR，r14保12BA98；1/3/7按remaining封顶。2843／0保旧2284，旧288/675/736/388/519/138＋ARM34全过、JSON5313完整解析、67freeze，sourcefb0eb70fbc636bc36b32c60bc02f69b6bd9bdaa578744a76abb59be7e4dfcd97。最终v4仅test计数比较/静态宏绑定，六旧gate/production输入未变沿用v3真执行，ARM在最终冻结后构建。
- 初稿漏真实整链/新file违约二次编辑/plan自比被拦；v1实际2828/47、v2 2835/4保全，修源LR边界与正确fixture/观测/切片不改216；父另拦误放行PC、加负例。原backup实际存在，不以ignore-aware find零结果重建历史；three新file缺中间态不追认。LSP test>5000不冒充clean，3个C11关键字特定误报有真实编译旁证，不改配置。
- 内部VPK126999B SHA2495de2b390076256388abf0267d763f9369e0a94ca8f1054bf5bba29eab4e6a仅程序/SFO，不交用户/部署/重打资源。本条下一initializer/byte/锁，随后另记030；菜单/GXM/音频/完整资源-CRO未成。

## 030：known-word byte／通用RSB／真实锁与同session297内部接受

- 已知整字+known源允许fineNULL byte写，不改其他3byte/wholeknown、epoch每真写+1，unknown无fine/readonly/max仍先拒。BSS原117081真清零使DBB014已知0，不采纳scout漏前置清零的unknown推测、不扩BSS细表。字节观察只用对齐word真值；generic整字写改为写前采知识、成功后记账，修真实cache漏计，失败不改counter。
- RSB通用op2−Rn、S0/S1正确C/V/shift，不钉PC；旧负例经许可改未支持ADC，word-only负例移真实unknownStack，保拒绝覆盖。真callee13×2+uncontended锁22纳入216+81=297，新增29store，6false含calleeBNE两次，Svc2D仍unsupported0/无fakehandle；whole与1/3/7已列比较字段一致，CPSR/epoch全数组未纳slice comparator。
- 3359／0、旧288/675/736/388/519/138＋ARM34全过；source identity12 unittest、JSON5313完整解析，67freeze，原字/字面量106项全与原code相等，source27e86060a32db5f6a21f769afeb1d1735a5a4c951f9fa5c63371e7d203845699，Main64326不扩门。
- v1实际3265/104夹具未装probe/RSB字段错/漏216overlay；v2 3305/21含真实记账时点缺陷及BL误字，父原字逐项audit后只修字不改原branch；v3 3357/2错snapshot/漏callee判词，v4才全过。所有失败/实际fresh中间态保存，LSP test6478>5000不冒称clean。独立review P2旧注释/宿主异常NO_GRID缓存/全slice覆盖局限如实保留。
- 内部VPK127201B SHAd5f78a32d4964bc182f9c13279df02dddc1338b630d7f39a208b24749799d464仅程序/SFO，不交用户/部署/重打资源。下一真实named-port/session、SM IPC/PID翻译，禁止先返回fakehandle后stub。菜单/GXM/音频/完整资源-CRO仍未成，无新original/device。

## 031：临时代派模型切换（用户决定）

- 下一轮起 Qwen3.8 Flash 暂时代替 DeepSeek；当前已在途 DeepSeek 轮次可完成，不中途换模型。27B仍暂停，恢复等用户通知。
- 只改变后续显式派发模型，不改全局模型／服务配置；同x99端点保持单请求。父正式执行、独立审查、实际备份与一次edit纪律不变。
- 此决定本身不构成回包API／端口／SM或游戏验收；该时刻最近接受仍为030，map后续单列032。

## 032：map原子8B回包／kernel provenance API内部接受，非SM服务

- 显式kernel byte网格与guest fine分开，读／known_word／byte／span同union，guest覆盖清失效kernel来源。独立owned mutable ledger保持const map，真实map-owner-generation/live＋外部trusted intent核plan，双epoch／三计数首写前全检，真实8B一次提交，完整backing receipt；FFFFFFFF payload合法，epoch饱和／wrap另判。旧注册签名和NULL保留，无部分初始化attrs新成员。
- 实际startup3610／0（旧3359覆盖保留），全旧288/675/736/388/519/138＋ARM34／0、identity12 unittest、JSON5313完整解析。67freeze、81原副本后核，source7d076cf7c0f994b0d09ea80ddbaaa7763343237e7bb05deab69e2e79da9dbb33，Main64326、各限额不扩。
- 首稿h5/c3未fresh逐次编辑与两轮被阻shell尝试保留，不能以通过抹去。独立BLOCK揭F1-F4／receipt问题后改正确契约；C半稿STOP后fresh+GO补完。首次正式3558／0；补52检查v2编译失败uint32*→uint8*，父窄scope亦漏span共用，Qwen正确STOP后fresh分开word bool/span count并纠正descriptor0x20，v3才3610／0。旧失败／半成品／会话不重构、不清理。
- Qwen复核无P1，mandatory缺测补alreadyguest-known两字保持／wrap。test7615>5000 too_large，不借editor cached clean称干净；host/ARM真编译另作证据。用户下一轮模型替换按031执行，原在途DeepSeek允许完成，非错派。
- 内部VPK128966B SHAa3ac7d3e39c38fd2e24d343d6f554d31810f81ee1db549f92abc6a6165e0e43f只程序/SFO，不交用户。**API生产零调用者，原链仍297/Svc2D unsupported，未实现端口／SM／虚拟PID或349**；下一真实endpoint/pair/PIDrealm/TLS绑所有权后连同cmd1接通。无新original/device/menu/GXM/audio验收，资源与旧用户包不动。

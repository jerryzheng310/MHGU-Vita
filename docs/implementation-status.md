# 实际状态

主线是复用 MHGURecomp，将 Switch MHGU 1.4.0 的 AArch32 游戏代码编译为 Vita ARMv7-A，并将 Horizon SVC／nnSDK 接到 VitaSDK。目标与任务见[要求](requirements.md)、[计划](psv-port-plan.md)。

## 当前盘面

| 项 | 状态 |
| --- | --- |
| 基准与输入 | 只读 `references/MHGURecomp`，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`；匹配输入在 `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`，资源在 `updated/romfs/nativeNX/` |
| 生成器 | 项目维护副本 `tools/aot/`，保留上游 MIT 许可；`gen.py`、`neon.py`、`nso.py` 与基准逐字节一致，`lifter.py` 增加双寄存器越界检查，并把 SWP／SWPB 发射改接访存桥。参考目录未改 |
| 游戏 C | main／sdk 与函数表已实际生成，当前输出 fresh `build/mhgu-gen/switch-1.4-v8/`（`aot_memory.h` 属 GAMELIB identity 输入，身份已真重生成）；生成代码不提交 |
| ARM 游戏码库 | 已实际编译归档（401 对象，全 ARMv7 VFP hardfloat、零警告），详情见下节；尚未链接为可运行程序 |
| 访存与系统接口 | CPU 的 LD／ST 已按宽度读写，跨 guest 相邻但 native 不连续的区域分片，EXCL／LDA／STL／SWP 按真实对齐 pin 原子；本地 CPU 路径已移除 `GUEST_BASE` 固定偏置，不是截断 identity。raw G2H／H2G 要求调用线程显式 borrow，反查不猜单一 bias，这不等于全部 HLE／gstr／调用方已改好。Loader、`kernel.c`／`dispatch.c`、VM／native 线程、HLE libc 与 IPC／SM 核心已编入库，本批 `src/aot/runtime/boot.c` 已在启动库内部把 `mhgu_aot_init`、`gamelib_load`、`loader_load`、`kernel_init`、`dispatch_init`、真实 fsRoots、time／input Native init、实际 NPDM 与原版 `nn::init::Start`＋原 rtld callbacks 串起并编入库，但**尚无生产 Native 入口调用 `rt_boot_start`**，所以仍没有可运行程序；生产入口仍是旧解码器，未在设备加载任何模块，FS provider 已编入但有显式限制，NativeService 创建的 shared 对象已有真实 USER_RW lease 与 0x13／0x14 映射，时间服务已接真 RTC64／steady／NetworkTick，输入 HLE 已接真实 SceCtrl（仅 Npad0 FullKey，未实机确认），raw `hid` IPC 服务与共享 ring 未注册未实现，AM／audio 等服务未实现；未映射访问会 fault，当前仅有源码／交叉编译与 SDK 链接结果，未设备执行 |
| 图形与流程 | 输入已接 BuiltinPort0 的 Npad0 FullKey（面键物理方位／摇杆 y-up 是 adapter 策略，未实机确认，不称操控已可用）；GXM、自写 shader、CG 音视频与同步、菜单及后续场景尚未接通 |
| 当前生产构建 | `src/app/vita_main.c` 经 `src/runtime/Makefile` 仍链接旧解码执行器，尚未替换 |
| 遗留手写组件 | `src/recompiled/` 未接生产，停止逐函数扩写；仅按实际接口审查可复用的 PSV SDK 叶 |
| 设备验收 | 0/5 场景（CG／菜单／选档／建角／村庄）均未验收，无可运行游戏 VPK；下一正常节点是原版 CG → 可操作原版菜单，含音频 |

## 本批 Kernel／Dispatch／VM 与原生线程

- Kernel：维护副本保留 upstream copyright／MIT，`references/` 只读。取消独立 `regions[]`＋`plat_commit`，QueryMemory 从 backed views 派生（含 u64 gap），guest `0x28` ABI 不变；`kernel_init` 只校验 Loader 已映射的 6 个 views（每模块 text RX／ro R／data RW），不重复 map 模块；TLS 是真 map，不 eager 占 64MB HLE heap。heap grow 走 append view，shrink／物理保留量分别计账；unmap 已提交 logical bytes 单独记，失败不按错误类别假推进。
- Range／Map：protect split 按实际 native offset／refcount，split 兄弟不误判 alias，真 alias／borrow／revoked 仍保护；MapMemory 建真 alias 而非 copy，源 perm 0 撤权＋unmap 成对核 backing／offset／size 才恢复；不承诺任意跨 view／alias 子区间，明确拒绝不支持项。NativeService 创建的 shared 对象已接真实 USER_RW lease，Horizon `MapSharedMemory`(0x13)／`UnmapSharedMemory`(0x14) 见下下节；`GuestCreateSharedMemory`／`TransferMemory`／物理映射等仍返回非成功（非一律 FATAL），无 fake 对象／handle；HLE libc 与 IPC／SM 核心见下节，其他服务不算已实现。
- 内存信息：GetInfo 5 保留 guest logical heap extent（不是 2.5GB 物理）；6／21 用 actual SDK free user＋owned physical，7／22 计 actual physical owned（含 pending）；不从 AOT archive 大小推 RAM，不编 GPU／AV 预留；未来真实资源先初始化再给 game sizing；超过实际分配能力的请求失败，不做 silent clamp。Native 设备内存查询尚未实际执行（代码／链接路径已有），不能称 PSV 容量测量通过。
- 线程／同步：原等待／交接、mutex／condvar／arbiter 算法改用 checked native atomic／currentThread TLS；native pthread 是 SDK 对象，Guest handles 独立不当 SceUID。线程 1MiB 是命名软件栈策略，不是硬件容量事实；create 前设真实 `PTHREAD_CREATE_DETACHED`，TLS 2048 bitmap，constructing 持有防未发布回收，Start／Close／Get／Set／GetId 锁内；仅无 handles 且已退出／未 start 且无 wait／self 使用才在 cond_destroy 成功后 free＋TLS 回收；destroy 失败 tracked pending 后续重试，不能说所有错误资源立即释放或设备线程已验收。
- Dispatch：真实 tables／排序／call，`rt_dispatch`／`rt_svc`／`rt_ticks`／`rt_udf`、`guest_call`、`g_fnprof`／`g_fnhook` 及相关函数导出已定义；未知未绑定 HLE／guest 入口 fail closed，不 0 返回，解释器／Forge 不启用。Ticks 用 exact u64 整数式实现 19.2MHz，不需 ARM32 不支持的 int128，语义未删。HLE libc 与 IPC／SM 核心见下节；FS／HID／时间等其他服务仍未实现，不能把核心当全部服务。
- 启动边界：没有新 boot caller 把 `mhgu_aot_init`／静态 gamelib／loader／kernel／dispatch／fsRoots／`nn::init::Start` 完整串进可运行程序，生产旧 `src/app/vita_main.c` 仍是 decoder。当批 HLE libc 与 IPC／`sm:` 核心已有真实实现；FS 由后续批次编入，HID／时间／AM／audio 等实际服务、GXM 自写 shader、CG 视频音频同步与输入未接；强 imports 可能因未实现 HLE 真实 FATAL，是正确 fail closed，boot 未通。

## 本批 HLE／libc 与 IPC／SM 核心

本节保留该批能力基线；当前 Native 共享内存与时间支持见下文。

- HLE libc／abort：`src/aot/hle/libc.c`／`abort.c` 与本地 `hle.h` 保留 MIT 出处；guest `memcpy`／`memmove`（重叠按方向）／`memset`／`memcmp`／`str*` 按 size 跨 native 不连续 views 读写，guest dst 返回 guest 地址而非 native 指针；AEABI div／rem／ARG64／STK／RET32 ABI 保持；`abort`／`exit` 为真实 native 行为。38 个 HLE names 与基准 `hle_symbols` 匹配；未知强 import 仍显式 fail，不用 `hle_register(NULL)` 默认 0，弱 ELF 0 合法。
- IPC：`src/aot/runtime/ipc.c`＋本地 `ipc.h` 实现 transport 与当批仅 `sm:` 的真 SERVICE 注册（本批已加 `fsp-srv`）；unknown service／cmd 返回有效 SFCO 非 0，transport 与 serviceResult 分层，不是默认成功服务。normal TLS `0x100` 与 SVC `0x22` useraddr／size 做真实边界；size>0x100／Wdesc 当前明确拒绝、不 silent 截断；X／A／B／C addr／size 按 u64 验不能超 4GB 窄截；raw window／frontpad／domain CMIF／inputID 界限与 response capacity 检查，domain data 不含尾 objectIDs。FS provider 见下节；HID／时间等其他服务尚未接入。
- Kernel session：handles 查表与 request holds 在 `g_klock` 锁内原子，Guest refs 0 且 holds 0 才 orphan；session／domain／service callbacks 锁外调用防 deadlock；handles 查表／request holds 与 release 路径按 refs／holds 判定，capacity precheck 在 Clone／convert 对象创建前；encode／Guest write 失败只回收本次新建未交付 handles／domainIDs 及其 refs，不误关已有 handles、不 snapshot 还原 Guest buffer；`ipc_return_object` 先取得 ref 后判容量，满 8 不 underflow。KThread 既有真实 detach／TLS bitmap／finalize 路径保留。
- Registry：ELF `hle_impls` 312B＝38 HLE＋旧 anchor（39 entries），`services` 16B＝2 entries `sm:`＋`fsp-srv`，真实 relocs 存在；partial `-r` 不编假 start／stop 实际范围（时间批 39 HLE＋anchor 320B／`services` 5＝40B；当前 69 HLE＋anchor 560B／`services` 5＝40B 见 input 段）。最终链接仍需 whole-archive 提取／KEEP 或 live 根保 section，whole-archive 不替代 GC retention；该批 HID／时间／AM／audio 未接，当前时间提供者见下文。
- 边界：`simd_int.c`／`neon.c` 与参考实际 byte-identical，是 portable C DSP／CRC／NEON AES，不是 JIT／interpreter／重写游戏函数。Kernel 共享／转移／physical 仍 explicit unsupported 非 0，无 fake 对象；必要后续 service 要真 native lease 再接，不冒充 HIDShared 就绪。仍无 boot caller；FS 见下节，HID／时间／AM／audio、GXM／AV 与输入未接；原版 mediaSubsdk0 仅识别不执行，native media HLE 未实现。

## 本批 FS／ROMFS provider

- 维护副本新增 `src/aot/runtime/{fs,romfs}.c`、`src/aot/include/romfs.h`（MIT 保留）。原 `nn::fs` guest SDK→`fsp-srv`→虚拟 RomFS，不新增 FS HLE；虚拟 RomFS 依原 hash／header／table／layout 与按需原文件读取，去 mod 叠加／arcmerge／bonus 合成，不改 game 函数、不是解释器；盘上原版资源／DLC 不因去合成被删／藏，`references/` 只读。
- FS provider 与 ROMFS 用真实 VitaSDK `sceIo*`：Pread／Pwrite／SceOff／st_size64，SetSize 用 ChstatByFd＋`SCE_CST_SIZE`、Flush 用 SyncByFd、GetSpace 用 Devctl(`"ux0:"`,0x3001,`SceIoDevInfo`) 实际值；checked guest 路径／descriptor／参数，无 G2H／BUFP 或 u64 未对齐 IN/OUT 强转；ROOT 外路径／`..`／`:`／反斜杠／截断／无 NUL 拒，NativeUID 0 有效，与 Guest KSession 独立；readonly cmd 53 真只读，unknown cmd 与未实现项非 0，不默认成功。
- Storage error／SHORT／RANGE／STATE 与 actualNativeError＋done 显式，IO 失败不填 0 冒成功；合法 RomFS hole 按段填 padding 0 继续。active／pending NativeOwner 定长 64 槽开前原子预留；Close 失败／mutex destroy 失败可达 pending，下一 activity retry，callbacks 锁外；HostFs 父 mount 与 childFile／Dir 引用、activeRoot 销毁后才释放，pending 不丢 UID。
- Save journal 沿 source 暂存／完整 commit marker／恢复路径：递归恢复目录、先旧 marker 恢复再新 delete、失败留完整数据／真实 partial；rename guard 防 pending 祖先路径变更。**只代码与编译／链接审查通过，未设备／掉电／文件系统功能执行，不称完整存档事务／原子性已证**。
- 显式限制：CreateSaveDataFileSystem cmd22 目前 unsupported 非 0；临时文件 IFile 仍 live 时 Commit 非 0 拒；journal 挂载递归 Delete／Clean 非 0 拒；同 root 并行 journal 挂载非 0 拒。正常已有路径读写 provider 已有实现，不能称所有 FS／存档完整支持。
- Roots／PID：`RtFsRoots`＋`rt_fs_set_roots`／`rt_fs_ready` 已声明，当前无 boot caller；ROMFS base `ux0:/data/mhxx/data/romfs`、save `ux0:/data/mhxx/save`、SD `ux0:/data/mhxx/sdcard` 是 API 约定，不是设备已部署／包已产出；资源 root 仍 `ux0:/data/mhxx/data`，logs `ux0:data/mhxx`，资源与 VPK 分开。IPC SendPid 用 Kernel 既有单 Guest 虚拟 PID `0x81`（`kernel.h` 共用常量），有 PID flag 才 `req.pid` 用该身份、不信 Guest 提交 8 bytes；fsp `SetCurrentProcess` 先 checked 8-byte span＋trusted PID 再分配 Service.state，payload 占位 0 合法，重复合法 PID 幂等，无 SendPid／未初始化非 0；不是 NativeSceUID。

## 本批 Native 共享内存 lease 与 SVC 0x13／0x14

- 本批仅 4 个 code 变化：`aot_memory.h`／`aot_memory.c`／`kernel.h`／`kernel.c`。NativeService 创建的共享对象由真实 `sceKernelAllocMemBlock(USER_RW)` lease 承载，`GetBase`／清零成功后才发 token，不是空句柄／固定 HLEGuestBase／identity；lease／native pin 均为 64 位代际令牌，表分别有 64／256 槽，UID 0 有效。Native creator owner、Guest handle、map refs、API／access holds 独立，close 顺序不释放仍 live 的块；native RW 填充与 Guest MaxR／RW 独立，native pointer 只在显式 begin／end pin 窗口稳定，不是跨线程 GuestBorrow。
- Horizon `MapSharedMemory`(0x13) 取 handle／addr／size／perm，`UnmapSharedMemory`(0x14) 为 r0 handle、r1 address、r2 size；由匹配 sdk.nso 的公开 `nn::os` wrapper 与实际 PLT relocation `_UnmapEjPvj`→f24a1740→SVC20 证明，不是只读 r1 当 addrOnly 的旧假设。实现校验同 object handle＋exact map record／backing／token／size／perm，GuestVA 0 经 used 合法；整对象 offset 0、不同 base 最多 4 映射，Guest perm 1／3 为 Factory GuestMax 子集，X／0／2 与部分／重复映射非 0 拒；同 backing alias 不 copy／clear，generic unmap／protect／range／shrink／MapMemory-source 不能拆共享视图。
- NativeOwner 释放、Guest close、Map unmap 的真实结果按 inout 消费一次；Native pin 为 BUSY；Free 失败保留原 UID／used／nbyte 为 pending，后续分配活动重试，NativeError 与 SwitchResult 分离；已 commit 的 Map／Unmap 按 bytes_completed 记真实 state。Unlock 出错按非 0 fail closed：atomic 存实际 Native 错误，guard 防同线程重入毒锁，跳过 unsafe onmap／析构，orphan 可达 pending；不宣称恢复或资源已净，只有真零 live 资源＋fresh mutex init 才清毒。
- 边界：本组只 NativeService 创建 shared 对象的基础，`GuestCreateSharedMemory`／`TransferMemory`／remote 等仍非 0 unsupported。Original Thread／IPC／VM CPU 布局、asserts、musttail、C++ guards、原 QueryMemory `0x28`＋64bit gap 保持，Shared type 6 沿本地 source。当批时间／HID 未注册、clock／context／ring 未填；时间批已注册 clock（见下文 时间批 段），raw `hid` IPC 服务与共享 ring 仍未注册、未实现，不零区冒真实 HID；当批 `hle_impls` 312B（38 HLE＋anchor）／`services` 16B（2 entries），时间批 39 HLE＋anchor 320B 见 time 段，当前 69 HLE＋anchor 560B（含 input 30 个 240B）／`services` 5＝40B 见 input 段。当前仅 4 Guest maps 的支持范围，不是任意远程 sharing 全实现。
- 标准 `stdint` 在 `stdatomic` 之前解决实际 SDK 头前提；SDK／flags 未改，无假类型／`-Wno`。完整归档身份与 SDK REL 见下节，证据见下节链接。

## 时间批：真实时间提供者与 Native copy handle

- 时间：`src/aot/runtime/time.c` 接真 Vita RTC64／steady／随机 source ID／原生 NetworkTick；SERVICE 为 `sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`，HID 未注册。MyRule 按真 RTC 转换，cmd101 需实际 AppUtil DST 初始化；LocationName／显式 Nintendo opaqueRule／admin 未支持非 0。
- 共享 cmd20：仅 local／steady／network 三路真样本均完整初始化、Native pin 已消费后提供一次不可变快照；网络未就绪明确非 0，本地／steady 独立，后续网络依赖请求会重采样。clock 快照不宣外部 RTC 更改／周期刷新。
- Native copy handle：creator-only owner＋IPC response 对象 hold；容量确认后分配 fresh copy guest handle 并保 copy 描述符；失败只回收本次 fresh／holds，不保留私有模板号、不关已交付 copy／maps；满表非 FATAL，partial owner 仍可达。当前无 boot caller 实际调用，不代表设备／联网／菜单已可用。

## 输入批：真实 Vita 输入 HLE 与 Native 事件

- 范围：`src/aot/hle/input.c` 保留 30 个原 `nn::hid` HLE 名（section 240B，计入总 69 HLE＋anchor 560B），Npad getter 接真实 Vita `sceCtrlSetSamplingMode`／`sceCtrlPeekBufferPositive`／`sceCtrlReadBufferPositive`；只有真实新 frame 或 raw 变化才推进 seq，0 count 缓存／noSample 不造进展。实际映射只有 BuiltinPort0→Npad0 FullKey，其它 id／style 全 0 无设备包；面键物理方位与摇杆 y-up 是 adapter 策略，尚未实机确认。
- 事件：只真实 effective Npad0 style 跃迁才通知，不伪造其它 controller。Native 持有 style 事件 producer，Guest 可读 managed true，Guest Destroy 走 Close，Native 不关闭已交付句柄；只禁 guestSignal 11，实际 SDK 可 Clear 12／Reset 17；GK 外 free＋close 后 wake，正常 poll／bind 回收无 Guest refs／producer；pendingAttach／shutdown 可 BUSY 并保留真实 root，不假全净。
- 限制：无 sensor／actuator handles（计数 0），未发 handle 的消费者 fail closed，不假静止／颜色／振动；`Color`／`ShowControllerSupport` 非 0 无假 UI，keyboard 无 device／noSample；无异步外接热插拔或逻辑断开后重连承诺。raw `hid` IPC 服务与共享 ring 未注册未实现，间接 SDK 初始化是否仍需它尚未知，不由 HLE 旁路推定一切 SDK init 已过。无 boot caller、无最终 ELF／游戏 VPK，CG／菜单／选档／建角／进村 0/5。

## 启动批：boot 库内部接线与 Native 主线程持有

- 链：`src/aot/runtime/boot.c`／`boot.h` 在库内部串真实 memory→静态表→Loader main／sdk→Kernel→Dispatch→真实 fsRoots→time／input Native init→实际 NPDM（真实 `sceIoOpen`／`sceIoRead`／`sceIoClose`，UID 0 有效，按 NPDM 要求校验 64B／META／栈，IO 失败不填默认成功）→原 `nn::init::Start`＋原 rtld callbacks（DT_INIT 优先，否则 `init_array`）；无 dummyMain、无 mod 循环，不直跳手恢复 nnMain。四个路径入参有界 copy，单一 NativeSupervisor 串行 contract。
- 持有与消费：Native 主线程 hold 在 publish 前且独立于 Guest handle（Guest 关闭或重用 handle 不丢完成态）；query 在 GK 下，不 join detached 线程也不 wait 共用 cond；BUSY 保 owner，释放按实际 pointer 消费 inout 一次，真实 cond late error 留 pending root，不猜 Result 类别；失败 partial 不 rollback；one-shot 指首次真实资源启动尝试不可 restart，不是禁止 release 重试：release 对每个持有只消费一次，BUSY 保 owner、pending NPDM close 可按保留状态重试，**不是全 Guest／FS／module／TLS／栈／provider shutdown**，也不声称所有 Native 线程资源已释放；主线程结束不擅停仍可能有 worker 使用的 time／input。
- 现状：**尚无生产 Native 入口调用 `rt_boot_start`**，生产仍旧 decoder；设备未执行 SDKStart／NN init，无最终 ELF／新 VPK，CG／menu／save／create／village 0/5。下一项是真实生产启动入口与最终链接闭合，并按实际 SDK init 补真正缺失的服务与 GXM／音视频。

## 亲和批：真实线程亲和性与 CPU 查询

- 真实 Native：亲和改接真实 VitaSDK，自身线程用 `sceKernelGetThreadId` 取 Native UID（bool valid，UID 0 显式合法，不 cast `pthread_t`）；只有实际 `sceKernelChangeThreadCpuAffinityMask` 返回 0 才记为已生效。回读用真实 `sceKernelGetThreadCpuAffinityMask`：负错误码保留上次已知 mask，Native 合法但本子集不可表示的 DEFAULT 0 令生效状态未知并向 Guest 返回非 0，不报成 SDK 错误、不装 USER_ALL，也不缓存 mask。
- 单核限定与 CPU 查询：Guest 句柄在 r0、ideal 在 r1、完整 64 位 mask 在 r2:r3，只有 ideal 0..2 且 r2:r3 恰为该编号 singleton 才映射 SDK user bits 16..18；第 4／system 核、高半、多核、负特殊 core、mask 0、未 start、已 finish、UID 未就绪一律非 0；CreateThread 对不支持的 core 在分配前拒绝，无 clamp、无 deferred。当前 CPU 只取已存在且真实 strong 的 `sceKernelGetCpuId`，本地头只有原型未说明返回域，把 0..2 当 Guest 同编号是适配 policy、未实机确认，其它返回按实际值 Fatal。
- 边界：Set 失败不更新 request／applied，Native raw rc 与 SwitchResult 分离，锁／解锁错误按实际 rc Fatal；生产入口仍未调用启动库，无 NN init 设备执行、无新 ELF／VPK、场景 0/5，也不断言实测 CPU。特殊 mask 可能触发原 SDK 断言，此保守子集不是完整 Horizon 亲和能力，也不是线程设备验收。

## 并行构建批：四任务并行 ARM 编译

- `archive` 新增 `--jobs {1,2,3,4}`，默认 1，`generate` 不加；最多 jobs 个 inflight TU，不先排满 401。本次 `--jobs 4` 实际 401 对象 compilerRc 0、零警告；配置上限 4，不是外部峰值 PID／耗时压测结论。
- 每 TU 独立 `logs/<obj 相对目录>.stdout.log`／`.stderr.log`（401×2＝802 份）；主线程 drain 后按 units 源序聚合 `archive.log`，`objs`／`ar` 成员始终源序。
- `compile-report.json` 成功／失败均记录 actual argv／source／object／compilerRc／state／detail／driverExit；spawn 未执行 compiler 时 rc 为 null 不伪 0；失败停止派新、inflight 自然收尾，不 timeout／retry／cleanup／reuse 失败输出。失败分支仅静态审查，未注入假 compiler／Host fixture。

## 当前编译产物

- 归档：`build/vita-aot-game/switch-1.4-v14/libmhgugame.a`，164,349,928 字节，SHA-256 `0e9842eabaaada80e6b6a22d02bae0c7bb91e85637097090a4422a1b4d8d391f`（与 V13 不同），gamelib id `4cd4f6a0f0cc435b`；生成输入为正常校验复用的 `build/mhgu-gen/switch-1.4-v8/`（gid 不变，复用由 driver 实际校验、不绕身份，CPU／memory／gen flags 未改）。`gamelib_entry.o` 与 `gamelib_static.o` 均含该 gid；旧 V7 生成与 V8／V9／V10／V11／V12／V13 归档、更早 kernel／loader／memory 批次保留，不覆盖、不改判。
- 401 个对象全部为 ELF32／ARMv7，VFP 寄存器参数 ABI、hardfloat；Clang ARM 前端配合 VitaSDK sysroot／头／archiver，保留 `musttail`、`bitreverse`、`Cpu` 布局与原静态断言、C++ guards，编译警告 0；本批 15 个 Native strict 源严格 `-Wall -Wextra -Werror` 通过，无 game／device 执行。strict 源为 memory／loader／gamelib_static／kernel／dispatch／libc／abort／ipc／simd_int／neon／time／fs／romfs／input／boot 共 15，加 `-Wall -Wextra -Werror -femulated-tls`；`native_mutex`／platform 走普通编译。所有 Native TU 带 `-D_POSIX_C_SOURCE=200809L -include bits/posix_opt.h`，真实 newlib overlay `-isystem` 保留；生成函数 `GEN_CFLAGS` 不加 POSIX／bits flag，也不用 SDK fake types／`-Wno-*`。地址表、函数表、数量及 `mhgugame_tables`、`main_fn_*`／`sdk_fn_*`、`mhgu_aot_*`、`gamelib_load`、`loader_*`、`kernel_*`、`dispatch_init`、`ipc_*`、`hle_*` 等导出已定义；`simd_int.c`／`neon.c` 与参考实际 byte-identical，是 portable C DSP／CRC／NEON AES，不是 JIT／interpreter／重写游戏函数；根 `Makefile` 的 `gen-game`／`vita-game` 与 `tools/vita/gen_game.py` 把 `src/aot` 原生源与本地头编进同一归档，id hash 取实际 `tools/aot` 与本地头。vfp／neon／gamelib 三头与基准逐字节一致，MIT 随 `src/aot/LICENSE`。
- Loader：`src/aot/runtime/loader.c` 是从基准移植的真实 NSO／MOD0 装载器，走本轮 guest 内存桥与真实 `sceKernelAllocMemBlock`；实现 dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS，按与原 `kernel_init` 相同的三个 native 视图装载 main／sdk（text→`ro_off`、ro→`data_off`、data→imageEnd，含 gaps／bss／page pad），RW 填充＋重定位，关 pin 后按 exact view protect text RX／ro R／data RW。新增 `mhgu_aot_protect_view` 只写 guest metadata，**不宣称 native USER_RW 变成可执行保护**；SVC range protect 的 split 已由 Kernel 按 native offset／refcount 实现，不支持项显式拒绝。两模块均按完整 32 字节 BuildID 校验；模块持久字段为 guest u32；sym／str／LZ4 的 borrow 只在当前线程范围内使用并关闭，`loader_symbol_at` 复制到 caller buffer，不返回已关闭的 native guest 字符串；不引入 4GB `GUEST_BASE`，不在 `plat_commit` 静默吞错。
- 静态表绑定：`src/aot/runtime/gamelib_static.c` 直接绑定真实 `mhgugame_tables`，校验非 NULL／`GAMELIB_ABI` 1／六个表指针／编译期同 gid 的 `GAMELIB_EXPECTED_ID` 字符串；不 dlopen、不建第二套 dispatch。
- 已知原版 subsdk0 **不是 mod**：它是 Nintendo nnMedia／OMX 媒体库（实际文件按完整 32 字节校验匹配）；基准 loader 原就不加载游戏自带 subsdk、只给 mod 算 layout，媒体走 HLE。本 Loader 显式识别该已知原版 id 并 LOG，不 map／执行；**Native media HLE 仍待实现**。未知 id／subsdk1..9／NRO／plugin 本批明确拒绝，无解释器。识别此文件不代表媒体功能已接通。
- 契约纠错：未解析的**强**导入显式 FATAL 并关闭 borrow，不用 `hle_register(name,NULL)` 默认返回 0 假成功；ELF weak 未定义合法 0 保持。独立 review 已修 LZ4 边界／checked length／off0／overlap copy。
- 访存后端 `src/platform/vita/aot_memory.c` 用真实 `sceKernelAllocMemBlock(USER_RW)`／`GetBase`／`Free`／`GetFreeMemorySize`（`info.size` 真填）：每 region 一个稳定 owned block，alias 共享同一 backing 并计数，borrow pin 防 free；同步复用既有 `native_mutex` 的真实 SceLwMutex，native 错误原样保留、不 fake 成 Switch 结果，不虚构 2.5GB。**只有源码与链接已核，未在设备执行任何分配**，不能称硬件分配已通过或性能可玩。
- TLS：按 manifest，所有 Native TU 统一 `-D_POSIX_C_SOURCE=200809L -include bits/posix_opt.h`，strict 源（memory／loader／gamelib_static／kernel／dispatch／libc／abort／ipc／simd_int／neon／time／fs／romfs／input／boot 共 15）加 `-Wall -Wextra -Werror -femulated-tls`（真实 libgcc emutls，重定位无 `R_ARM_TLS_LE32`）；生成函数 `GEN_CFLAGS` 不加 POSIX／bits flag。未造 TLS／exidx／global thread token 替代；归档字节数不等于运行内存，也不代表设备容量验收。
- partial SDK REL：`build/vita-aot-game/jobs4-sdk-rel-v1/game-jobs4-sdk.rel.o`（已按 V14 重新链接，字节与 V13 REL 相同；SHA-256 `17724ade84c27ed4229fcf549dbc6a16707552514b929a3cddb61cdbeb38f883`）链接 installed SDK、真实 libpthread 与真实 SceCtrl／Rtc／AppUtil stub；`sceKernelGetThreadId`／`sceKernelGetThreadCpuAffinityMask`／`sceKernelChangeThreadCpuAffinityMask`／`sceKernelGetCpuId` 四个真实亲和／CPU API 均解析为真实 strong（GetUid 在 LibKernel，affinity Get／Set 在 ThreadMgr，GetCpuId 在 Sysmem），仍无 Native 设备执行；`rt_boot_start`／`rt_boot_query`／`rt_boot_release` 与 `kernel_main_owner_finished`／`kernel_main_owner_release` 五个新导出为真实 strong，NPDM 的 `sceIoOpen`／`sceIoRead`／`sceIoClose` 同样 strong；actual referenced pthread／SceKernel／SceIo（16 项）／SceRtc／SceAppUtil 与 libgcc emutls 均 real strong，`sceCtrlSetSamplingMode`／`sceCtrlPeekBufferPositive`／`sceCtrlReadBufferPositive` 三项真引用同样 strong，Native lease 6 API／Kernel creator／native begin-end、time／input provider 与 native event create／release 已导出定义；atomic32 实际编入 ARM，无未解 atomic-runtime 外部，nativeMemory／Kernel／ipc／time／input／boot 无 `R_ARM_TLS_LE32`。Native TU 仍全带 `-D_POSIX_C_SOURCE=200809L -include bits/posix_opt.h`，strict 15 源加 `-Wall -Wextra -Werror -femulated-tls`，`GEN_CFLAGS` 不加这些。`hle_impls` 560B＝69 HLE（含 input 30 个原 `nn::hid` 名 240B）＋旧 anchor、`services` 40B＝5 entries（`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`，无 hid service）实际登记并有真实 relocs，boot 的两个 rtld callback 是动态注册、不增加静态 HLE 名；最终 ELF 仍需 KEEP／live 根，whole-archive 不替代 GC。真实剩余 CRT／math、可选图形／游戏 hook 配置与最终 section boundary 等清单见 report；这是可重定位链接检查，不是设备／文件操作执行，**不是最终 ELF／VPK／设备 native 分配或场景验收**。
- 并行构建批证据（当前身份）：[archive CLI／AST 前端报告](evidence/static-native/engine-entry-chain-v1/aot-archive-jobs-front-v1/)、[V14 ARM 归档](evidence/static-native/engine-entry-chain-v1/aot-archive-jobs4-arm-archive-v1/)、[401 对象并行构建核对 V2](evidence/static-native/engine-entry-chain-v1/aot-archive-jobs4-verify-v2/parallel-build-report.json)、[jobs 4 SDK 产物报告](evidence/static-native/engine-entry-chain-v1/aot-archive-jobs4-sdk-artifacts-v1/artifact-report.json)。
- 亲和批证据（历史，不作当前身份）：[Kernel 严格前端编译 V2](evidence/static-native/engine-entry-chain-v1/aot-thread-affinity-front-compile-v2/)（Kernel 0 警告）、[V13 ARM 归档](evidence/static-native/engine-entry-chain-v1/aot-thread-affinity-arm-archive-v1/)、[SDK 产物报告](evidence/static-native/engine-entry-chain-v1/aot-thread-affinity-sdk-artifacts-v1/artifact-report.json)、[native API 导出](evidence/static-native/engine-entry-chain-v1/aot-thread-affinity-native-api-v1/native-api-export-report.json)与[代码关键 hunk 验收](evidence/static-native/engine-entry-chain-v1/aot-thread-affinity-code-final-review-v1/code-acceptance.json)（父关键 hunk review，不是独立 clean review）。启动批证据（boot V12 归档与其 SDK 产物报告只作历史，不作当前身份）：[boot 严格前端编译](evidence/static-native/engine-entry-chain-v1/aot-boot-front-compile-v2/)（boot 0 警告）、[boot 批 Kernel 同源严格](evidence/static-native/engine-entry-chain-v1/aot-boot-front-compile-v1/)（boot 与 Kernel 各 0 警告、各一次尝试）、[V12 ARM 归档](evidence/static-native/engine-entry-chain-v1/aot-boot-arm-archive-v1/)、[boot SDK 产物报告](evidence/static-native/engine-entry-chain-v1/aot-boot-sdk-artifacts-v1/artifact-report.json)。输入批证据：[Kernel 严格前端编译](evidence/static-native/engine-entry-chain-v1/aot-input-front-compile-v1/)（Kernel 0 警告）、[input 严格前端编译](evidence/static-native/engine-entry-chain-v1/aot-input-front-compile-v4/)（input 0 警告，Kernel 同源 strict 0）、[ARM 归档](evidence/static-native/engine-entry-chain-v1/aot-input-arm-archive-v1/)、[SDK 产物报告](evidence/static-native/engine-entry-chain-v1/aot-input-sdk-artifacts-v1/artifact-report.json)。time 批证据 aot-time-front-compile-v3／v4、aot-time-arm-archive-v1 与 aot-time-sdk-artifacts-v1 只作历史，不作当前身份。复用的 [V8 生成](evidence/static-native/engine-entry-chain-v1/aot-shmem-generate-v1/) 与 [Unmap ABI](evidence/static-native/engine-entry-chain-v1/aot-shmem-sdk-abi-unmap-v1/actual-unmap-abi-chain.json)、旧批次结果与证据原样保留。

## 通用发射修复

`extra_ldst` 的 LDRD／STRD 分支在 `rt == 15` 时会引用不存在的第二个寄存器。项目副本在发射访存前走现有 `Unsupported` → `rt_udf` 路径，不扩寄存器数组、不屏蔽告警、不逐函数替换。

新生成产物中有三处对应的错误收口；全量 ARM 编译日志为零告警，原两条越界告警已消失。这只解决明确的 `r16` 发射越界，不声称所有字面量池、noreturn 边界或 ARM 指令合法性均已处理。

**下一项**：接真实生产 Native 启动入口并闭合最终链接，让已编入的启动库真正被调用，再按实际 SDK 初始化补真正缺失的服务与 GXM／音视频；不造 dummyMain、空成功服务、假 HID ring 或假 TLS／exidx／KEEP symbols，不覆旧受保护的 `Makefile`。FS／ROMFS provider、`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s`、输入 HLE 与启动库源码已实现并编入库，但生产入口尚未调用 `rt_boot_start`；生产仍是旧 decoder；CG／menu／save／create／village 均未设备验收，0/5 场景不变，无可运行 GameVPK。

原始结果：`evidence/static-native/engine-entry-chain-v1/aot-memory-generate-v1/`、`aot-memory-arm-archive-v1/`、`aot-memory-sdk-artifacts-v1/artifact-report.json`、`aot-memory-final-review-record-v1/`、`aot-memory-final-code-freeze-v1/`；上一轮 `aot-lifter-port-*` 与旧产物保留，不改判。

资源根保持 `ux0:/data/mhxx/data`，日志 `ux0:data/mhxx`；程序 VPK 与资源分开。开发侧只审查代码与 Vita 编译产物，不做 PC／Android 游戏对照或功能夹具；功能由用户上机确认。环境与构建命令见[环境](vita-environment.md)。

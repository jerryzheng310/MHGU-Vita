# 变动记录

## 当前方向

- 以只读的 `references/MHGURecomp` 为基准，直接复用 AOT 生成器、runtime 与游戏代码，系统 API 统一按 Switch MHGU 1.4.0 的 Horizon SVC／nnSDK 接到 VitaSDK；图形按 NVN 语义适配 GXM。
- 开发侧做代码审查、Vita 交叉编译和产物检查；功能由用户上机确认，不做 PC／Android 游戏对照或新增功能测试基座。

## 已完成的构建接入

`gen-game`／`vita-game` 已生成 main／sdk C 与 ARM 静态库；Clang ARM 前端保留上游 `musttail` 和 `bitreverse`，SDK 提供目标 ABI、sysroot、头与 archiver。必要的 `lz4` 只安装在项目局部环境。产物不是可运行 VPK。

## 本批生成器维护

将基准四个 AOT 工具及 MIT 许可复制到 `tools/aot/`，其中三个工具保持逐字节一致，仅在 `lifter.py` 增加 LDRD／STRD 第二寄存器越界检查。构建入口及源码身份哈希改为使用实际维护的副本；参考目录未改。

重新生成并全量 ARM 编译后，原越界告警已消失，编译日志零告警。当前静态库及未接入边界见[状态](implementation-status.md)，后续任务见[计划](psv-port-plan.md)。不据此声明游戏或全部指令语义已验收。

## 本批：AOT 访存桥与 SDK 叶

- 新增 `src/aot/include/{cpu.h,vfp.h,neon_rt.h,gamelib.h,aot_memory.h}` 与 `src/aot/LICENSE`／`README`；vfp／neon／gamelib 保持与基准逐字节一致，`Cpu` 布局与 offsetof 断言未改。
- CPU 的 LD／ST 改为按宽度读写并分片，EXCL／LDA／STL／SWP 按真实对齐 pin 原子；本地 CPU 路径已移除 `GUEST_BASE` 固定偏置。原生后端 `src/platform/vita/aot_memory.c` 用真实 `sceKernelAllocMemBlock` 等 SDK 叶，互斥复用 `native_mutex`。归档 386 对象、零警告。
- 已做 partial SDK REL（Sysmem／emutls／pthread 叶），并修掉若干后端确定缺陷（raw 保留）。**未最终链接、Loader／Kernel map 与静态入口未接、未上机**，产物与边界见[状态](implementation-status.md)。

## 本批：Loader 与静态表绑定

- 新增 `src/aot/runtime/loader.c`（真实 NSO／MOD0、dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS；main／sdk 三视图映射、RW 填充与重定位、关 pin 后 exact-view protect text RX／ro R／data RW）与 `src/aot/runtime/gamelib_static.c`（realm `hgugame_tables`、ABI 1、六表指针、编译期 gid 校验，无 dlopen、无第二套 dispatch）；`rt.h` 维护副本与本地 CPU 同目录。
- 已知原版 Nintendo media subsdk0 按完整 32 字节 id 识别但只记录、不 map／执行，Native media HLE 仍待实现；未知 id／subsdk1..9／NRO／plugin 明确拒绝，无解释器；未知强导入显式失败而非假成功。
- 新归档 `build/vita-aot-game/switch-1.4-v5/libmhgugame.a`（388 对象、零警告）与真实 partial SDK REL `loader-sdk-rel-v1/game-loader-sdk.rel.o` 已产出；**生产启动链仍未接**：没有 boot caller 调用 Loader／Kernel／Dispatch，Kernel 内存表／预算／TLS／线程／IPC 仍待 port。完整产物身份见[状态](implementation-status.md)。
- `tools/vita/gen_game.py` 仅修正清单 `note` 人读文字；编译输入、id、metadata 哈希逻辑不变，旧 archive 的 raw 记录保留。

## 本批：Kernel／Dispatch／VM 与原生线程

- 维护副本新增 `src/aot/runtime/kernel.c`／`dispatch.c`、本地 `src/aot/include/kernel.h`／`platform.h` 与 `src/platform/vita/platform_vita.c`，并扩展既有 guest 内存／native 线程实现；upstream copyright／MIT 保留，`references/` 只读，同组 local CPU 头保持、不混 `GUEST_BASE` 高基址。Kernel QueryMemory 从 backed views 派生（含 u64 gap），`kernel_init` 只校验 Loader 已映射的 6 views；heap grow／shrink／unmap／physical 保留分别计账；protect split 按 native offset／refcount，MapMemory 建真 alias、不支持项显式拒绝；共享／转移／物理映射未接 native lease 时 SVC 返回非成功，无 fake handle。
- 线程改用 checked native atomic／currentThread TLS，native pthread 对象与 Guest handles 分离；1MiB 只是命名软件栈策略，TLS 2048 bitmap，create 前 `PTHREAD_CREATE_DETACHED`，仅安全回收后 free＋TLS；destroy 失败 tracked pending 重试。Dispatch 真实 tables／排序／call、`rt_dispatch`／`rt_svc`／`rt_ticks`／`rt_udf`／`guest_call` 与 profile／hook 导出已定义，未知入口 fail closed；Ticks 用 exact u64 19.2MHz 式，无 int128。HLE libc 与 IPC／SM 核心见下一批；当批其他服务仍未实现。
- 当批归档 `build/vita-aot-game/switch-1.4-v6/libmhgugame.a`（391 对象、零警告）与 `kernel-sdk-rel-v1/game-kernel-sdk.rel.o` 已产出；**没有 boot caller** 串 `mhgu_aot_init`／静态表／Loader／Kernel／Dispatch／`nn::init::Start`，生产入口仍是旧 decoder。产物身份与证据见[状态](implementation-status.md)，旧批次保留不改判。

## 本批：HLE libc／abort 与 IPC／SM 核心

- 新增维护副本 `src/aot/hle/{libc,abort}.c`、`src/aot/runtime/{ipc,simd_int,neon}.c` 与本地 `hle.h`／`ipc.h`，MIT 出处保留。guest libc 覆盖 `memcpy`／`memmove`／`memset`／`memcmp`／`str*` 与 AEABI div／rem／ARG64／STK／RET32，`abort`／`exit` 为真实 native 行为；`simd_int.c`／`neon.c` 与参考 byte-identical，是 portable C DSP／CRC／NEON AES。
- IPC transport 为真实实现，当批仅 `sm:` 服务注册（后续批次已加 `fsp-srv`）；sized／descriptor／domain 边界校验，session 的 request holds 与锁外释放、失败时只回收本次未交付对象。
- 新 ARM 归档与 SDK REL 可重定位链接已产出，`hle_impls`／`services` 实际登记 section 通过；产物身份与详情见[状态](implementation-status.md)。**仍无 boot caller**，其他 service、GXM／AV／输入与设备场景未接。

## 本批：FS／ROMFS provider 与 fsp-srv

- 新增维护副本 `src/aot/runtime/{fs,romfs}.c`、`src/aot/include/romfs.h`（MIT）；原 `nn::fs` guest SDK 经 `fsp-srv` 到虚拟 RomFS，不新增 FS HLE，按原 hash／header／table／layout 按需读原文件，去 mod 叠加／arcmerge／bonus 合成，不改 game 函数、不是解释器，盘上原资源／DLC 不动。
- FS／ROMFS 用真实 `sceIo*`（Pread／Pwrite／SceOff／st_size64、SetSize ChstatByFd＋SCE_CST_SIZE、Flush SyncByFd、GetSpace Devctl）；路径／descriptor／参数 checked，拒 ROOT 外／`..`／`:`／反斜杠／截断／无 NUL，readonly cmd 53 真只读，unknown／未实现非 0；Storage error／SHORT／RANGE／STATE 与 actualNativeError＋done 显式，owner 64 槽开前原子预留、失败 retry、锁外 callback、销毁顺序保 UID。
- 存档 journal 沿暂存／commit marker／恢复路径，递归目录恢复、先旧 marker 再新 delete、失败留完整数据或真实 partial，rename guard 防 pending 祖先变更；**只代码与编译／链接审查通过，未设备／掉电执行**。显式限制：cmd22、临时文件 live 时 Commit、journal 递归 Delete/Clean、同 root 并行挂载均非 0；`RtFsRoots` 仅 API 约定、无 boot caller。当批归档 `switch-1.4-v8` 与 `fs-sdk-rel-v1` 已产出。

## 本批：真实时间提供者与CopyHandle

- 接入真实Vita时间提供者；共享快照需真实网络样本，本地／steady独立，网络未就绪明确非零。
- IPC回复持有共享对象，容量确认后生成独立copy句柄；399对象零警告，真实SDK RTC／AppUtil部分链接通过。
- 产物身份见[实现状态](implementation-status.md)；HID、启动、GXM／音视频与最终VPK仍待完成，实机验收0/5。

## 本批：Native 共享内存 lease 与 SVC 0x13／0x14

- `src/aot/include/aot_memory.h`、`src/platform/vita/aot_memory.c`、`src/aot/include/kernel.h`、`src/aot/runtime/kernel.c` 把 NativeService 创建的共享对象接到真实 `sceKernelAllocMemBlock(USER_RW)` lease，token／pin 代际槽、UID 0 有效；creator owner／Guest handle／map refs／holds 独立，Free 失败留 pending 重试，Unlock 错误 fail closed 不宣称恢复。
- Horizon `MapSharedMemory`(0x13)／`UnmapSharedMemory`(0x14) 按匹配 sdk.nso 的公开 wrapper＋实际 `_UnmapEjPvj` PLT relocation 实现，校验 object／map record／token／size／perm，最多 4 映射；`GuestCreateSharedMemory`／`TransferMemory`／Physical 等仍非 0 不支持。时间／HID／clock／ring 未接，服务仍只有 `sm:`＋`fsp-srv`。
- fresh `build/mhgu-gen/switch-1.4-v8` 生成、`build/vita-aot-game/switch-1.4-v9/libmhgugame.a` 与 `shmem-sdk-rel-v1` 已产出；0/5 场景未验收，无 GameVPK，下一步用该 lease 接真实时间／HID。

## 本批：真实Vita输入HLE与Native事件

- 保留30个原输入HLE名称并接真实SceCtrl采样；当前只映射Npad0 FullKey，不伪造其它控制器或传感器能力。
- Native事件与Guest托管句柄分离；400对象零警告、真实SDK SceCtrl部分链接通过，身份见[实现状态](implementation-status.md)。
- 原始HID IPC／共享ring、启动及GXM／音视频仍待接线；无游戏VPK，实机场景验收0/5。

## 本批：原始启动库与Native主线程持有

- 启动库内部接原`nn::init::Start`与模块初始化；Native主线程持有独立于Guest句柄，不造替代Main。
- 401对象零警告、真实SDK部分链接通过；释放仅消费库自有持有，产物身份见[实现状态](implementation-status.md)。
- 生产入口尚未调用启动库；最终链接、缺失服务与GXM／音视频待接，无游戏VPK，实机场景0/5。

## 本批：真实线程亲和性与CPU查询

- 线程亲和性接真实VitaSDK，以自身Native UID设置／回读；不再忽略mask报成功。
- 仅支持逻辑核0–2与对应单核mask，其余非零拒绝；401对象零警告、真实SDK部分链接通过，身份见[实现状态](implementation-status.md)。
- 尚无生产入口调用启动库，无游戏VPK，实机场景0/5；多核／特殊core可能触发原SDK断言。

## 本批：四任务并行ARM编译

- 归档驱动新增`--jobs 1..4`，默认1；按用户要求用4个worker编译独立C文件。
- 401对象零警告，802份独立流日志与固定归档顺序核对通过，真实SDK部分链接通过；身份见[实现状态](implementation-status.md)。
- 仅构建调度变化，未改游戏线程策略；无新游戏VPK，实机场景仍0/5。

## 本批：Native事件响应复制

- 匹配SDK客户端读取copy句柄，补齐Native事件对象持有与IPC响应复制。
- owner-only不占Guest模板句柄；401对象零警告，真实SDK部分链接通过，身份见[实现状态](implementation-status.md)。
- AM服务尚未注册，未证明SDK初始化或实机进场；无新游戏VPK，实机场景仍0/5。

## 本批：Native AppUtil启动前置

- 启动库新增真实`sceAppUtilInit`前置，严格检查返回码并公开本次尝试状态。
- 401对象零警告，四worker编译与真实SDK部分链接通过；身份见[实现状态](implementation-status.md)。
- 仅补Native库启动条件，AM与生产入口仍未接通；无新游戏VPK，实机场景仍0/5。

## 本批：原指令生成策略

- Vita生成显式采用原指令策略，保留原词校验，不再注入14项上游扩展hook依赖。
- 全新V9与V17四worker归档核对通过，401对象零警告，真实SDK部分链接通过；身份见[实现状态](implementation-status.md)。
- 仅生成策略与身份校验变化，非截图、帧同步或图形音频验收；无新游戏VPK，实机场景仍0/5。

## 本批：生产 Native 入口、短枚举 ABI 与 link 子命令

- 新增生产 Native 入口：真实调用 `rt_boot_start`，并按实际主线程完成与 boot 资源所有权状态等待／释放；不替换原游戏入口。
- 统一生成 C、Native 运行时和入口的 VitaSDK 短枚举 ABI，保留 `Cpu` 布局／断言及 `original-instructions` 策略；四工作线程全量归档通过。
- 新增受输入／GID／ABI 校验约束的 `link` 子命令，使用真实 SDK CRT／库完成 ELF 链接和静态核查；未制作 SELF／VPK、未上机，AM／GXM／音视频仍未闭合。

## 本批：SM 未注册服务结果域

- 修正 `sm:GetServiceHandle` 未注册服务的结果域：返回 `0x1015`，Kernel 的 `R_NOT_FOUND=0xF201` 与其他 IPC 分支不变。
- 按匹配原 SDK 的条件回退与实际 ARM 产物核对；保持 Gen V10、原指令策略、GID 与 CPU 布局不变，新归档及真实 SDK ELF 链接通过。
- 未新增 VI／AM 服务，未执行 ELF 或上机；Native GXM／音视频与原场景验收仍未闭合。

## 本批：Native GXM context 资源所有权

- 新增真实 SDK GXM 初始化、五私有块、GPU／USSE 映射与 context owner；调用方须给真实回调，不暴露 context／提交 GPU，全局初始化保留至进程结束，失败保留实际根，UID 0／offset 0 独立合法。
- V20 四工作线程归档通过：402 对象、16 strict、804 独立流日志、零警告；真实 SDK ELF 静态核查通过，完整身份见[实现状态](implementation-status.md)。
- 尚未接原游戏 NVN 消费者，无新 VI／AM 服务、窗口、渲染器或 shader；未执行 ELF／上机，无 SELF／VPK，原场景验收仍 0/5。

## 本批：图形路线调整（3DS 级能力 + Switch 资产）

- 决定不做 NVN 翻译：NVN 入口只作场景提取，渲染能力按 3DS／PICA200 级自建，shader 项目自写并用 open-shacccg 离线编 GXP，纹理离线预转 ETC1，资产仍用 Switch 资产。
- 只读证据：main 解析 477 个 NVN proc 到两张表，名字→槽位已导出；按 GXM 能力分类 A229／B157／C89／U3。规范见[图形路线](graphics-architecture.md)。
- 未写图形代码、未改源码、未执行；里程碑为 M1 只读清单 → M2 debug 场景（角色／武器／怪物，验证 uniform 逆向）→ M3 CG → M4 菜单／存档／建角／村庄。

## 本批：romfs 12.3 GB 镜像、set 服务与 NVN 入口

- `src/aot/runtime/romfs.c`：修掉两条叠加的移植缺陷——`tables_size` 是**虚拟末端偏移**（12.3 GB），旧代码按它 `calloc` 整幅镜像，且另有一条 `tables_size > SIZE_MAX` 的**静默** `goto out` 让 ARM32 上必然失败却没有任何日志。现在只分配元数据尾巴（约 2 MB），越界检查改用真实分配长度，`scan()` 的七条静默失败路径全部带路径与字节数，构建失败也留一行进度。设备结果：`[romfs] 35531 files, 2321 folders, image 12.3 GB`，`main_started=1`。
- 新增 `src/aot/hle/set.c`（nn::settings：0/1/2/3/4/5/6/8 与 `set:sys` 3/4/23，命令表取自参考工程 `runtime/services/misc.c`，缓冲区经 b/c 描述符与 `ST8` 桥接写入）与 `src/aot/hle/nvn.c`（75 个 NVN 入口，guest 句柄 + 固定侧表，未实现入口计数并返回 0）；`gen_game.py` 接线。设备结果：`[set] cmd 5 (language list): 18 of 18 entries written`，`fsp-srv`／`set` 均通过。
- 诊断：桥接致命日志现在带**当前 guest 函数地址**（`rt_dispatch` 每派发一次普通存储）与**实际发给游戏的堆大小**，并打印 native 返回地址栈供离线反查；一次「有人用空 `this` 调构造函数」的崩溃由此定位到 `0x00a87810`。纯粹的每调用开销（函数环形栈）已还原。当前 VPK 与归档身份见[实现状态](implementation-status.md)；场景验收仍 0/5。

## 本批：Switch 资源格式实测（M1 只读普查）

- 新增 6 个只读解析／验证工具（全部带 `--selftest`）：`asset_inventory.py`（ARC 表级普查）、`switch_tex.py`（TEX1 + BC1/3/4/5 + BC7 六模式 + `--probe`）、`switch_mod.py`（MOD 0xD4 规则逐条计分）、`mod_render.py`、`mod_decode.py`、`gui_gfd.py`。全量普查：**14,511 个 arc／258,272 成员／越界 0**，`TEX\0` 54,927、`MOD\0` 17,755、`GUI\0` 4,915。
- MOD 0xD4 结构已证：四条恒等式（ΣvertexCount、Σ(vc×stride)、ΣfaceCount==totalIndex−primCount、索引缓冲 2×(totalIndex+1)）在两样本精确成立；144 字节变换块在 294 块上满足 `center==(min+max)/2`；顶点解码已能出图（s16×1/256 @+0 为压缩、f32 @+0 为未压缩）。TEX format `0x1f` = BC5 由法线不变量数值证明（99.8% vs 91.3%）。
- 明确未解：`vtype` 语义、村庄 chunk 放置矩阵、TEX `0x17`（BC3/BC7）、GUI 节点→几何、BC7 模式 0/2（本机无三子集表，显式报错不编造）。方法学结论记入新文档：[Switch 资源格式](formats/switch-arc-tex-mod-gui.md)；场景验收仍 0/5。

## 本批：启动失败可见化、fsp-srv 中性应答与资源包

- 提示屏改为纯 CPU 路径：消息离线烘焙为一张 RGBA 图（`tools/vita/bake_res_screen.py`），运行时一次 `memcpy` + `sceDisplaySetFrameBuf`，不再依赖 GXM；设备上 CDRAM 帧缓冲返回 `0x80024309`（无空闲物理页）后主内存回退成功并真实显示。GXM 三次尝试的失败事实逐条记在 `res_screen.c` 顶部注释。
- `src/aot/runtime/fs.c`：`IFileSystem` 14 与 `fsp-srv` 1003／1004／1006／1011 按参考实现给中性全零应答，新增 64 项一次一行的 `fs_note`；未知 id 仍回 `FS_IO_ERROR`（不对可能改数据的命令编造成功）。`gen_game.py` 的 21 处 I／O 失败统一走 `io_die`，输出具名步骤而非裸 traceback。
- 新增 `tools/vita/make_resource_package.py`：产出 ux0 相对路径的 1.4.0 资源包，并在打包时预演运行时的 romfs 约束（深度 ≤32、段名 ≤254、ux0 路径 <2048、有点号前缀或大小写同名即拒绝）。当前归档 V46（409 对象／23 strict／零警告）、真实 SDK 链接 rc 0、诊断 VPK v28 与资源包身份见[实现状态](implementation-status.md)；场景验收仍 0/5。

## 历史

旧变动、失败、告警与设备记录保留在原始 `evidence/`、构建目录、实际文档备份与 Git 历史中，不再复制到当前任务表。源码、游戏输入、参考工程和资源原件未清理。

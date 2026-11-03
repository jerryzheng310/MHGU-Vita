# 原版执行运行时

本目录保存从旧平台子目录搬来的实际执行、内存和运行调度实现，不是独立验证应用。目标与状态分别见[要求](../../docs/requirements.md)和[实施现状](../../docs/implementation-status.md)。

## 模块职责

- `backend_entry*`：当前受限 ARM 执行、指令／路径边界和栈传送；`backend_entry_internal.h` 与 `backend_entry_transfer.c` 是已接回主机／ARM构建的内部拆分。
- `guest_map*`、图像／资源读接口：客体地址空间、权限、已知性与输入检查。
- `runtime_run*`：持久会话、后端生命周期与结果报告。
- 程序入口在 `src/app/`；3DS 用户态 HLE 桥在 `src/compat/3ds/`；Vita I/O 在 `src/platform/vita/`。
- 主机回归源在 `tests/runtime/`，不打入 VPK。

## 当前边界

原始宿主配对到 `0x100008` 前仍只绑定历史源码。当前新根版本caller736／wrapper388／服务514／核心675／前缀138及ARM34均父真实运行通过。生成路径真实执行SVC后四条，再执行原caller五字，写全局handle并原子POP至 `0x12AAE4`停；合法r3 scratch仅在私有事务视图处理，旧transfer保护不放松。用户source927ff...实机只到12AAE4；新TLS已内部288／0及全旧回归／ARM，通过真实MRC／LDR／STR／BX至12AAE8，源f387...9d04，不是新实机或菜单验收。512B TLS真实session-owned、C7／known0。后续持续有限A32已内部501／0及旧回归／ARM接受：新启动模式BSS真实epoch／owner预约、原池锁链44词和另址11词及切片通过，不逐PC加pin或每helper交付。旧profile边界保留；新支持子集并非全ARM/Thumb。不能跳过服务或填写假成功继续；原版五场景、GPU桥和音频仍未完成。

源码职责、构建和 `ux0:/data/mhxx/data` 新默认入口已落实，不回退旧根；日志仍在父目录。VPK只有程序／SFO，资源独立交付。`state_json.[ch]` 为Vita与host共用生产JSON，最大结构报告实测5313B、6144容量含NUL余830B并标准解析。witness体机械移到backend_entry_init.c；wrapper／caller专用收据仅host witness，未加设备JSON字段。当前内部源7d076c...a9dbb33，默认内部入口startup-continuous；原297路径不变，新增map原子8B回包／来源API后3610／0及全回归／ARM接受，不交此包。部分byte fine仅显式startup/bss_epoch profile的mainTLS，旧档NULL；BSS/STACK依然word知识网格且有epoch，known整字内known-byte写可表述，未知词内部分写无fine仍拒。同值byte写改word epoch、饱和先拒。泛MRC验证init descriptor/map pin、SP目标走shared preflight；VMSR仅known03000000、不碰hostFP，CPU guard含FPSCR。N/A handle=null、ring8／6144不变。Single别名共享frame事务、全PUSH每槽epoch可推进预检；process只显式startup建档，init seed/prepared plan核真实binding/owner/policy，type20仅u32差零扩展3reg转换属性、无linear区域/大小/backing。216无阶段间setPC、切片封顶不偷执行返回目标。通用RSB=op2−Rn及S0/S1；成功store后按写前知识记账，byte只改1byte/推进epoch，BSS观察用实际对齐word。297实际停Svc2D前且unsupported0，不返回fake port handle；新map API尚无生产调用者：kernel byte来源与guest fine分离，读取／word／byte／span用union；const map＋独立owned mutable ledger，trusted intent／实际map-owner-generation／两epoch全检后一次8B提交，receipt核完整backing，FFFFFFFF payload合法，guest覆盖清失效来源。下一named-port/session/SM IPC未接通；生产TLS kernel网格／旧coarse helper／kernel-pointer pin仍须在服务集成前收口。全slice CPSR/epoch数组对比尚未覆盖，不能声称全状态等价；绑定源／失败见实施现状。**生成测试与交叉构建不是新版原镜像、设备或五场景验收。**

## 环境

本机 SDK 与局部 newlib 覆盖保持不动，使用[已核实环境](../../docs/vita-environment.md)。不重装 SDK、不引入其他项目路线，不把主机 glibc 头用于 ARM 构建。第一版仍要求原版五流程、GPU 渲染和完整配套音频，不以这个受限启动后端代替交付。

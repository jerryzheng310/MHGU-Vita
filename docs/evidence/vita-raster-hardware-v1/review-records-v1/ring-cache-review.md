## Result
事实（已核）：5 个 context block 全部 `USER_RW`（cached）——gxm_scene.c:3218-3227；native_gxm.c:217-247 只把 bases + `MapFragmentUsseMemory` 返回的 offset 直接塞进 `CreateContext`（286）。写/读配对：VDM=命令流、VERTEX=顶点+vertex default UB、FRAGMENT=fragment default UB+命令、USSE=USSE ring，全部 **CPU/SDK 写、GPU 读**；app 从不读回任何 ring；HOST 纯 CPU 侧。gxm_scene.c:1978-2035、2368-2395 证实 `Reserve*DefaultUniformBuffer` 返回的指针就是 `sceGxmSetUniformDataF` 的写入目标 → uniform 确实落在 rings，patcher UBUF（3371-3372,3406）只给 patcher。全 Repo 无任何 dcache writeback/invalidate（grep 只命中不相关的 dispatch.c）；所有 mesh/index/pack/overlay/patcher 块均 `USER_RW_UNCACHE`（520）→ **4 个 GPU ring 是本渲染器唯一 cacheable 的 GPU 输入**。

“SDK 是否 flush”仍未知：VitaSDK gxm.h 对 `SceGxmContextParams` 字段、`sceGxmMapMemory` 的 attr、`Reserve*`/`Set*DefaultUniformBuffer` 全无 cache 说明（全头文件仅 `driverMemBlock` 一处提到 uncached），vita-headers db/SceGxm.yml 亦无文档；`sceGxmFinish` 为 void。故**不能**用 draw/Finish 返回 0 断言 ring/uniform/USSE 数据对 GPU 可见——只能记为“cacheable 且无应用侧维护”。

最小安全修法评估：只把 4 个 ring 的 block type 改 `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE`、HOST 保持 `USER_RW`。`NgxConfig` 布局与函数签名不变，type 本就是 caller-explicit 且 native_gxm.c 原样透传 `sceKernelAllocMemBlock`，无 compat/绑定冲突；`MapFragmentUsseMemory` 无 attr 参数、USSE 用 NC 也成立（biko3-vita 正是四个 ring 全 `USER_MAIN_NC_RW` + 静态 cached hostMem + 同 READ|WRITE 映射 + 零 cache 维护，并照常写 default UB 后 draw）。代价仅 CPU 侧写 ring 变 uncached，可接受。

## Evidence
- `sed -n 3216,3227p gxm_scene.c` → HOST/VDM/VERTEX/FRAGMENT/USSE 全 `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW`；`cfg.attrs[0..2]=READ|WRITE`。
- native_gxm.c:217-247（`attrs[i-NGX_BLOCK_VDM]`→`sceGxmMapMemory`；`sceGxmMapFragmentUsseMemory`）、260-286（`hostMem/…/fragmentUsseRingBufferOffset`→`sceGxmCreateContext`）。
- `grep -rn "Dcache|Writeback|InvalidateRange|SyncVMDomain" src/` → 无平台侧命中。
- biko3 `src/render/gxm.cpp:2248-2252` rings=`SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_NC_RW`；`:256-266` 同 READ|WRITE/USSE 映射；`:53` `static uint8_t g_hostMem[...]`；`:2360-2369` 写 reserved default UB 后直接 draw。
- 残余风险：NC 只解决 CPU 侧；若设备依旧全 clear，则需实验区分“GPU 侧 ring 读缓存/命令流”与 uniform 本身，不能靠日志推断。

## Open questions
none
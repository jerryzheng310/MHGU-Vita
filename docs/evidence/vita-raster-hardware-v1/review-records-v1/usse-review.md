## Result
只读闭合：在这 4 个允许文件中**未发现** USSE 地址或 ShaderPatcher 分配回调的代码级偏差。app 传给 patcher/context 的每个 USSE offset 都是 `sceGxmMap*UsseMemory` 返回值的原文，且 vertex/fragment USSE 分配回调为 NULL（走 SDK 默认 bump），所以不存在 app 漏加 Map 基偏移、byte vs instruction 换算或区块重叠的代码点。“最终 GPU entry 可见”无法由这些文件证明，且真实 offset 数值从未打印；不能据 rc=0 宣称 USSE code 在硬件上执行正确。

## Evidence
| 段 | 位置/原文 | 地址/offset 流向 | 判定 |
|---|---|---|---|
| VUSSE 块 | gxm_scene.c:3373 `gs_blk_alloc(...,"gs_vus",GS_USSE_BYTES,...)`；:520 `USER_RW_UNCACHE`；opt=NULL | base 未记录 | 仅内核默认对齐；map 成功未打日志 |
| VUSSE map | gxm_scene.c:611 `sceGxmMapVertexUsseMemory(b->base,b->bytes,&b->usse_offset)` | :401/:618 → :3410 `pp.vertexUsseOffset` | 原值直传，无加法 |
| FUSSE map | gxm_scene.c:612 同型 fragment 调用 | :3413 `pp.fragmentUsseOffset` | 原值直传 |
| USSE 回调 | :3402 `memset(&pp,0,sizeof pp)`；:3404 仅设 host 回调 | `vertexUsseAllocCallback`/`fragmentUsseAllocCallback`=NULL | 无 app 端 base+bump，漏加基偏移不可能发生 |
| host arena | :501-509 16B bump over `gs_host` 0x10000；:3377 `GS_BLK_PLAIN` 不 map | :3404 | CPU-only，不产生 GPU entry |
| buffer arena | :3362-3363 `GS_UBUF_BYTES 0x4000` map READ；:3406-3407 | 与 USSE 无关 | 与 USSE 块无重叠 |
| ctx USSE ring | native_gxm.c:246 map；:253/:277 `fragmentUsseRingBufferOffset=usse_offset`；size 16K 见 gxm_scene.c:3226 | 独立 memblock、独立 Map 调用 | 契约上不与 patcher 区重叠；数值未记录 |
| VP/FP 绑定 | gxm_scene.c:2746-2747 `sceGxmSetVertexProgram(s_ctx,s_vp)`/`SetFragmentProgram(s_ctx,s_fp)`；:3473/:3500 用 `sceGxmVertexProgramGetProgram(s_vp)` 建 FP | 句柄 | 最终 GPU entry 在 SDK 对象内部，不可见 |

SDK 依据：gxm.h:1468-1475 “Resulting offset … to be used with ::sceGxmShaderPatcherCreate”；结构字段 1371-1378 与赋值一一对应；`GetVertexUsseMemAllocated`/`GetFragmentUsseMemAllocated` 在 1810-1811，app 从未调用。

补充观察（非判定）：aot.log 无 “map vertex/fragment usse failed”，且 “opaque fragment program … rc=0x0”；但 `GsBlk.usse_offset` 只存不印，`NgxInfo` 仅暴露 `usse_offset_known`（native_gxm.h:152），故若硬件 Map 返回非 0 offset（模拟器常为 0），本路径按契约仍正确但日志无法证实。nativeGxm 的 ring 类型为 `USER_RW`（gxm_scene.c:3220-3227），与 USSE code 块的 `UNCACHE` 不同；每帧 Finish/显示交接推进说明命令 ring 确实被消费，故不能据此解释“无 fragment”，仅留作核对项。

## Open questions
none（补打 `s_blks[VUSSE/FUSSE].usse_offset` 与 `info.usse_offset` 属写/编译，需另行授权）。
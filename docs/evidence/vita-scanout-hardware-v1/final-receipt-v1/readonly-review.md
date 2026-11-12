## Result
根因已证实：`0x80024003` 是 `SCE_KERNEL_ERROR_VARANGE_IS_NOT_PHYSICAL_CONTINUOUS`（`/usr/local/vitasdk/arm-vita-eabi/include/psp2/kernel/error.h:50`），**不是** SceDisplayErrorCode（那是 `0x8029000x`）。唯一拒绝点是 `gxm_scene.c:2615` 的 `sceDisplaySetFrameBuf`：其 `fb.base` 是 `GS_IDX_COLOR`，该块在 2843 行分配，而 472 行把内存类型固定为 `USER_RW_UNCACHE`=`0x0C208060`（即 `USER_MAIN_NC_RW`，`psp2common/kernel/sysmem.h:47`），**不保证物理连续**。LCD scanout 要求整块 framebuffer 是一个物理连续 varange，内核因此拒绝；所有 46 个 `InitSwizzled` 均 rc=0、staged base=70500000/data=707be000 正确（aot.log:79-262），失败只发生在最后显示提交。

## Evidence
| 对象 | 路径:行 | 类型/大小/对齐 | GPU 映射 | SetFrameBuf 参数与结果 |
|---|---|---|---|---|
| `GS_IDX_COLOR` | `src/platform/vita/gxm_scene.c:2843` 分配、`:472` 类型、`:2610-2616` 提交 | `0x0C208060 USER_MAIN_NC_RW`；`GS_FB_BYTES=0x1FE000`（2,088,960 B=510 页），`opt=NULL`，无 alignment，base 未打印 | 2844-2846 `sceGxmMapMemory(READ\|WRITE)`，成功 | base=color，pitch=960，960x544，A8B8G8R8(0)，NEXTFRAME → **rc=0x80024003**（aot.log:331-332） |
| res_screen fb | `src/platform/vita/res_screen.c:107` 类型、`:116` 取整、`:131` base、`:271-278` 提交 | `0x09408060 USER_CDRAM_RW`；`(RS_FB_BYTES+0x3FFFF)&~0x3FFFF`=`0x200000`，无 alignment opt | 无 GXM | 同 pitch/宽高/格式/同步，base=0x61100000 → 成功显示（aot.log:336-337） |

次序/回调：GXM 注册 `gs_display_queue_cb`（`gxm_scene.c:2808-2812`，pending=2）但从不 `sceGxmDisplayQueueAddEntry`；实际路径是 2605 `sceGxmFinish()` → 2615 直接 `sceDisplaySetFrameBuf(NEXTFRAME)`。同一直接调用在无 GXM 的 res_screen 成功，故次序不是错误来源；`native_gxm.c` 无显示提交，无需改。

**最小修复契约（仅 display surface）**
1. `gxm_scene.c:2843`：只对 `GS_IDX_COLOR` 改用 `SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW`（`0x09408060`），字节 `(GS_FB_BYTES+0x3FFFF)&~0x3FFFF`=`0x200000`；可给 `gs_blk_alloc` 加 type 参数，但 472 的默认值保持 `0x0C208060`。2844 的 GXM `READ|WRITE` 映射、teardown 的 unmap/free 不变。
2. 仅当 CDRAM 分配返回 `0x80024309` 时，回退 `USER_MAIN_PHYCONT_NC_RW`=`0x0D808060`（`sysmem.h:32`，物理连续主存；本日志未实测），并记录首个 rc。**不得回退普通 `USER_RW_UNCACHE`**。
3. `gxm_scene.c:2617` 增加 `gs_fail_setf("display SetFrameBuf rc=0x%08x type=0x%08x base=%08x pitch=%u", ...)`，使 `gxm_scene_last_failure()`（`gxm_scene.h:248`）把真实 rc 交给 res_screen；当前该路径只有 `gs_log`，屏幕退化为默认 "scene failed; see ..."（aot.log:334-335）。
4. 不改 depth/pack/skin/bones/overlay/ubuf/USSE/host（继续 `0x0C208060`），不改 UBC/swizzle/资源/宏/pose/game AOT。

**未知**：`display.h`/`psp2common/display.h` 未声明 framebuffer base 对齐，当前 color base 从未打印；res_screen 的 CDRAM 路径未设 alignment opt 即成功（base 0x61100000），故契约不加对齐 opt，只新增 base 日志供下次上机确认。内核内部拒绝逻辑只能由 enum 与内存类型差异证实，SDK 无驱动源码。

## Open questions
none
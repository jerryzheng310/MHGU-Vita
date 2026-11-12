## Result
1MiB 不是纯手猜：`docs/textures.md:127` 记录 v26 真机把 `0x40000` 从“文档下限”改成 1MiB（`0x805b0017`），`gxm_menu.c:730-734` 更注明 1MiB 是 vita2d/官方样例值；但这是“能初始化”的地板，不是容量证明。恢复 SDK 默认 16MiB 会多占 15MiB CDRAM（`gxm.h:52` 说明 DEFAULT 下参数缓冲来自 CDRAM），而本地无任何用户预算约束或溢出/水位计数支持 PB-OOM，故当前不应据此猜增；16MiB 只能作为需用户批准的单变量真机 A/B。

## Evidence
- `gxm_scene.c:3291-3295` 注释：1MiB；`0x40000 drew SCE_GXM_ERROR_DRIVER`；并明写“does not claim the SDK's old default was wrong”。`:3297` flags=DEFAULT，`:3301` 值 `0x100000`。
- `git blame` 该段：值由 `df3bfa4` 2026-11-10 引入，`6a5908d` 2026-11-12 仅扩注释未改值；后者的 `git show` 显示 1MiB 在“revert speculative overrides”中保留 → 未被作者视作临时猜值。
- SDK `gxm.h:65` “Must be 0x40000 or higher”；`:1223` DEFAULT=16MiB；`:52` `PB_LPDDR`（默认走 CDRAM）；`:54` SHAREDPB_OPEN 时 size 仅为最小值。当前 flags 非 SHARED，故为 CDRAM 独占。
- `native_gxm.c:8` `NGX_PARAMETER_BUFFER_MIN 0x40000`，`:92` 只校验下限，`:151-153` 原样透传，无上限/预算校验。
- 本地出处：`textures.md:99-100`“真机驱动要求 1 MiB（0x40000 实测返回 0x805b0017）”；`:127` v26 表；`vita-environment.md:46`；`graphics.md:87`；`status.md:60` 均为描述而非容量论证。
- 用户预算：`docs` 无“参数缓冲”预算条目；`memory.md:10` 只给 CDRAM 112MiB 硬预算，`:59` GXM 内部池 ~6MB 是**假设**，`:61` 纹理 80/96MiB 档，`:76` 明说真实预留未测（待测2）。1MiB 是否计入那 ~6MB：unknown。
- 内存成本：+15MiB≈纹理档 16–32MiB 预留的同一量级；96MiB 档按 §4 算术将超 112MiB，80MiB 档余量趋近 0（PB 归属假设未定，仅算术评估）。
- 对照 `biko3-vita/src/render/gxm.cpp:2241` 用 `SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE` → 16MiB 在真机另一程序可行，但不证明本场景需要，也不证明黑屏根因。
- 容量 unknown：无溢出计数；`0x805b0017` 是通用 DRIVER 错误，归因仅为“改后不复现”的相关性。模拟器同 1MiB 正常既不能反证硬件（PB 容量语义可能未模拟），也不能证实。

## Open questions
- 是否批准“仅改 parameterBufferSize=16MiB”的单变量真机 A/B（需改码、构建、上机，超出本只读任务）；以及 `0x40000→0x805b0017` 的单因素归因是否按现状接受。
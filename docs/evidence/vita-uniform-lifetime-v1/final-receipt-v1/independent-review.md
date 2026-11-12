## Review（纳入父新增两条例外核对）

**Correct**
- 删除本身仍是“同值写”等价：Reserve 已把返指针写入 default 槽（SceGxm.cpp:3754/3709），Set 只是同槽赋值（:4363/:3979），且 Set 不清 `was_*_reserved`（仅 Reserve 置位 :3753/3708、Draw 清 :2458-2467）。所以机械删除**不会新增“未预留的 Draw”或二次预留错误**——那些形态删除前后完全一样。
- 但正因如此，删除**也不能**声称把 draw 统一成 Reserve→SetData→stream/texture→Draw；实际生命周期如下（预存，非本候选引入）。

**Finding**
- P1 `gs_draw_bones`：V/F 预留 2345/2360 → 两次 LINES Draw（LESS、ALWAYS）共用同一次预留，第二次无新预留，只靠槽 14 仍指旧指针；emulator 下 draw1 已推进并清标志，draw2 不推进 → 实机是“已消费预留再用”，属未证区，删除无法改善。
- P1 `gs_draw_gizmo` 2659-2795：顶部 V 预留 2659 在 `s_fp_bg≠NULL` 时**无人消费**（bg 2679-2730 自行预留 V/F；emulator 因 used 未推进，2689 返回同一指针，与 2659 别名）；axes 循环 2762-2795 每个 axis 只重预留 F，V 靠那次（别名）预留供 3 个 Draw。`s_fp_bg==NULL` 时 2659 的预留恰是 axis0 的 V 预留——**无条件删它是错误**。
- 若父要按真实 Draw 生命周期修，最小且无条件的形态是：gizmo 删 2659 顶部预留、改为 axes 循环内每 axis 预留 V+F（bg 分支保持自有 V+F）；bones 在 ALWAYS Draw 前再预留 V+F 并重上传 mvp/tint。此为**非等价改动**（改变 ring 消费、sky f0/f60 打印的 vbuf 地址），应作独立候选。

**Merge verdict**: OK with notes —— delete-only 13 处可安全做候选（等价去冗余，13 个错误分支不可达）；生命周期对齐版须另立候选，不得与“删 13 处等价”混述；`SetDefault 取消预留` 仅假设，emulator 已证否（:3753/3708/:2458-2467）。
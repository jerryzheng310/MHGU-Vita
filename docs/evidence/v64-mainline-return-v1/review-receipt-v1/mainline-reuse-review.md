## Review（只读核对，未写/未构建/未测）

基线：`watchdog_diff --stat` 显示这 7 个目标文件（fs.c、boot.c、boot.h、rt.h、ipc.h、aot_main.c、gen_game.py）工作树无未提交改动；现有 WIP 只在 `src/runtime/*`、`src/compat/*`，不与写者冲突。

### 1 旧 RomFS 可复用（结论：可整文件复用）
- `/root/MHGU-Vita/docs/evidence/static-native/engine-entry-chain-v1/aot-fs-final-review-v2/actual-source-doc17/src/aot/runtime/romfs.c:300-447` 生成的是**真镜像表**：`name_hash`（302-206 行 `h=parent^123456789`、rotate-xor）、0x50 头/`DATA_START 0x200`、`nativeNX` 大小写归一，与基准 `references/MHGURecomp/runtime/romfs.c:153-155,267-268,193-201` 一一对应；文件数据走真实 `sceIoPread`（462-532），不是假资产。overlays 在 310-313 明确 `base-only image` 拒绝。
- 无假成功：短读返回 `ROMFS_IO_SHORT`（528-530），`storage()` 把任何非 OK 映射 `FS_IO_ERROR`（旧 fs.c:97-105）、越界 `FS_INVALID_ARG`（93）；默认 cmd 也是 `FS_IO_ERROR`（119-121），未采用基准 `services/fs.c:39,470` 的 `(ok)` 假成功。
- UID/ownership：哨兵是 `fd=-1`+`used`（romfs.c:222-232），UID 0 有效；close 失败置 `pending` 并保留 `used`（256-270），`retry` 只碰 pending（271-280）；open/dopen 失败自行 release（240-255）；短读累加按 uint32 且逐段 clamp，`g_lock` 全程持有、无递归 → 旧注释“不丢 ownership/短读不溢出/锁正确”成立。

### 2 旧 fs.c 禁止整文件覆盖
现 `src/aot/runtime/fs.c` 有旧版没有的改进：1005 真返回 0（1831-1834）、1003/1004/1006/1011 `resp_size 0x10`（1835-1840）、trace/`fs_note`（33、1471）。只搬 4 段：`#include "romfs.h"`；`storage` 79-127 + `open_romfs_storage` 128-131；`rt_fs_set_roots` 的 romfs stat+`romfs_open`（旧 1624-1663 中约 15 行，可丢无用 `g_romfs_base` 1613/1659）；200/203 → `open_romfs_storage`（旧 1822-1829）。**202 必须继续 unsupported**：现 1827-1835 行为不改，只把 1-3、1619-1626 与 1820/1829 的 “romfs layer deleted” 文案换成真实原因（无已核 data-id 路由），不得“只有一个 root”就回 storage。

### 3 200/203 同 view
基准 `references/MHGURecomp/runtime/services/fs.c:461-466`：200 与 203 都 `ipc_return_object(open_romfs_storage())`（同一镜像），202 → `MAKE_RESULT(2,1001)`。故“200/203 共用一个 view”**与基准语义一致**；唯一差异是不做 overlay 合并（单棵用户 updated 树），属已记录简化、非假成功。若将来要区分 base/patch 内容需第二 root = 架构决策，本任务不做。

### 4 入口/路径
旧 `aot-production-entry-final-review-v4/actual-source2-doc9/src/platform/vita/aot_main.c:16-19,70-139` 可直接复用：路径 `ux0:/data/mhxx/data{/romfs}`、save、sdcard，与 `boot.c:174,224-227` 一致；BUSY 循环（100-112）与 post-release 校验（120-133）符合当前 boot.h 契约。**boot.c/boot.h/rt.h/ipc.h 无需改**（rt.h:109-120 已含 romfs 语义）。缺陷：91/96/110（及 117）失败 `return 1` 时仍可能持 owner、且未试 release——不发假完成（非 0），但丢状态；最小修=这些路径先 `rt_boot_release()` 一次并记录结果（BUSY 原样），再 return 1。启动前失败走 `boot_fail_result`（boot.c:60-64）不持 owner，不会带 owner 杀 main。

### 5 gen_game
`NATIVE_SRCS`(151-171) 与 `NATIVE_STRICT`(185-202) 加 `src/aot/runtime/romfs.c`；`RUNTIME_HEADERS`(231-246) 加 `src/aot/include/romfs.h`（仅 manifest 哈希 798-799/1038-1050，不动 GAMELIB_ID：`gamelib_id` 只看 GAMELIB_SRCS，531-552）。`LINK_ENTRY`=`DIAGNOSTIC_ENTRY`=aot_main.c(252/256) → aot_main.c 必须单文件 `#if`：`!MHGU_DIAGNOSTIC_SCENE_LINK` 编生产 boot main、=1 保留 v64 scene main（scene 头/内嵌 pack 只在 diag 分支 include），否则 `DIAGNOSTIC_REQUIRED_SYMBOLS`(257-258) 或“scene 当生产 main”必坏其一。

### 5 文件契约（各一次 edit 可满足）
1. 新 `src/aot/include/romfs.h`←旧文件原样（含 `RomfsIoResult`）
2. 新 `src/aot/runtime/romfs.c`←旧文件原样
3. `src/aot/runtime/fs.c`←头注释+include+storage/root_init+200/203+202 文案（5 处 hunk，一次 patch）
4. `src/platform/vita/aot_main.c`←`#if` 双入口（生产=旧 70-139+失败时 release）
5. `tools/vita/gen_game.py`←3 个元组插入
**否决“NVN 着色器翻译”用语**：NVN 仅 scene extraction，shader 由本项目自写 GXM/离线 GXP；本补丁无媒体/NVN 实现，写者不得写成 CG/菜单已通。

### 阻塞（需父决策，不自作选择）
- 单文件双 main 是唯一 5 文件内方案；若要求 diag 入口独立成文件 = 第 6 文件，需父明确扩围。
- 建议父跑（我不跑）：`tools/vita/gen_game.py archive`（新 out）→ `link`（production）与 `link --diagnostic-scene` 各一次。

- Merge verdict: **OK with notes**（5 文件可行；上面 1 项扩围决策需父确认）
## 复核（只读，未运行任何命令/未编译）

**结论：OK — 原 P1（唯一 cleanup）已闭合，未发现 P0/P1。** 口径差异一处：`summary.json` 记 `hunks: 29`，任务口述 30；`c-fix.diff` 实为 29 个 `@@`，请以文件为准（不影响判读）。

**原 P1 闭合证据**
- `block_alloc` 322-357：`uid>=0` 时先 `block->uid/owned` 登记（337-340），再打 MEM alloc 日志；`SceMemBlockGetBase` 失败分支（348-356）只写 `no_free_here=1` 并 `return rc/-1`，`free_rc` 与内层 `block_release` 已整段删除。全文件 `free_rc` 0 命中。
- `block_release` 仅两处调用：1124（out0/out1）、1132（dpb），都在 `case_cleanup` 1070-1145 内。故同一 uid 只会被 free 一次，失败路径不再重试；`case_cleanup` 无 `g_stop_all` 早退，Delete→Term→free 顺序与 Delete/Term 失败 retain 语义未变。

**logger→owner 顺序（已核）**
- `log_fail_stop` 206-215：首错置 `g_log_failed/g_stop_all` 并 stdout 一次（`if (g_log_failed) return;` 保证只一次）；`log_printf` 250-259 不再截断，format/overflow 直接停。
- Init 1195-1203、Create 1270-1278、sysmodule 1422-1432 均“成功先登记 owner（`library_owned/decoder_created/g_sysmodule_owned`）再判 `g_stop_all` → case_cleanup”；dpb/out 由 block_alloc 先登记 uid，故 alloc 日志失败后 cleanup 能真释放，不泄漏。`decode_call/decode_available/stop_drain/feed_one/case_run` 的停点齐全，cleanup 仍允许。

**close/退出（已核）**
- closes 移到 `out:` 内、SUMMARY 之前；close rc 或 pointer 残留 → `overall=2`，`close_fail/store_ptr/catalog_ptr` 入 SUMMARY；`log_close` rc 影响 exit 且失败仍保 fd（未改动处已看过）。

**P2（仅记录，不阻塞）**
1) `block_alloc` 341 的打点失败后仍会走一次 `sceKernelGetMemBlockBase`（同一 alloc stage 的第二半，非新 decoder stage，owner 已登记故不泄漏）；若要求严格“日志后即停”，可在 346 前加 `if (g_stop_all) return -1;`。
2) `PROBE done overall=%d` 在 `log_close()` 之前写，故 log-close 失败时日志末行 overall 仍可能为 0 而进程 exit=2；stdout 已有 `log close failed` 提示，属自记录边界，非假成功。
3) `zero_au` 改 UNKNOWN 后，case C 若硬件回显该空 AU 时间戳，会出现 `unknown>0` 的纯测量 FAIL（`meas_add` 已显式计入），不会误判 duplicate/假 PASS——符合你的方向。

**未证硬件边界（不变）**：`DecodeStop/DecodeAvailableSize` 仍为 extern 候选；AvailableSize 语义、pitch×544×4 写入范围、DPB≥frameMemSize/1MiB 取整、Stop 是否正是末两帧来源，均需实机日志。本轮仅静态复核，未跑 SDK 编译；builder 的 O1/fshort 未评；旧 `avc-probe-review-before-v2` 偏离记录未改写、旧 review 状态未改。
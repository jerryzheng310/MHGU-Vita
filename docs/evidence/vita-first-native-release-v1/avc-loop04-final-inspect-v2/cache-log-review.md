## Review
**Correct（证据）**
1. 原直写机制未变：`log_write_direct` 290-310 保留 v3 全部主体（fd 0 靠 `g_log_open` 294，partial 循环 298-307，`rc<=0`/overrun→`log_fail_stop` 300/304；283-284 同时置 `g_log_failed`/`g_stop_all`）。64 KiB batch 只在 `feed_one` 1486 开启、1488 关闭、1489 统一 flush；body 所有 return（1358-1469，含 Native 错误/取消）都经过该 flush。溢出时先 flush 再 memcpy 338-343，无越界；`len>cap` 走直写 331-336；`log_fail_stop` 不再入 log，无递归 flush。flush 失败返回 FEED_ABORT 1490，不重试、不重复已持久 prefix。
2. 非 batch 路径仍直写：只有 `feed_one` 改 `g_log_batch_active`；Init/Query/Create/stop_drain/cleanup/summary 都在 batch 外。`log_close` 563-565 先强制 flush 再 close；close 失败保留 fd 并返回 rc，flush 失败经 `g_log_failed` 使 main 2364-2366 退出 2。注释 45-51 与 LOG batch 行如实声明 manual exit 可能丢当前 AU RAM 尾行，未称 buffered 字节已持久。
3. 像素审计：`g_frame_scratch` 276 为普通 BSS、64B 对齐；`PROBE_FRAME_BYTES` 99-105 = 2,088,960。`slot_scan` 966 整帧 memcpy 后，967-982 仍对完整 522240 word 计算 changed/first/digest（digest 每 128 word 取样与 v3 相同）。`slot_prepare` 898-900 每次 decode 仍重置全 payload sentinel 与双侧 guard。matrix 1090、preview 1153 均 present 刚 scan 的 scratch；`avc_probe_video.c` 801 先 copy 到 staging、864 `sceGxmFinish` 后才返回，下一 slot 覆盖 scratch 安全。

**Finding P2** — 未授权第二 edit 删掉的 2 行 `_Static_assert` 只损失 `PROBE_FRAME_BYTES` 与 presenter header 常量的编译期互校；当前数值一致（main 99-105 对 `avc_probe_video.h` 的 960×544×4），且 present 对 bytes 不符会拒绝，故无现时错扫/越界。按禁令不提议复原、不重分类；若未来另获 GO，最小 patch 是在现有 assert 后补一行等值断言。被删原文不在 diff，未编造中间 SHA/mtime。
**Finding P2** — flush 失败的 `g_stop_all` 在 AU 末才可见（1488-1490），该 AU 内 decode/scan 已完成；失败后的行被 354/325 有意丢弃，只保留已写 prefix、不重试。此即“batch 延迟 IO 最多 1 AU”的语义区分，代码未声称即时停止或 buffered 已持久。

**Merge verdict: OK with notes**（无 P0/P1；helper diff 仅 PROBE_NAME v3→v4；`PSVExecuted=false`，受只读约束未编译/未跑测试，不据此 block。）
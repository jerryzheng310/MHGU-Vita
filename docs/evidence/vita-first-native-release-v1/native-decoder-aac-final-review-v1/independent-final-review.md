## Review（仅静态复核 0666 快照；未编译/上机，SDK rc0 与 LSP 采信 parent）

- **Correct ①** `movie.c:990-1057`：stop/reset 锁内只置 `keep_pending`，1055 unlock 后 1056 才调 `decoder_keep_pending`；其调用点仅 968/1056/1549，全在锁外（783-798 自锁），无锁内重入。
- **Correct ②** `914-929` allocfail 复用 `decoder_cleanup`（754-781：先 `native_aac_close`，成功后才 guestfree；728-745 仅在真实 `_ZdlPv` 调用后清地址），并把 leftover 的真实 aac/guest 回填；`953-957` 任一 owner 非零即 PENDING，不再 blind 0。
- **Correct ③** `1510-1526` 在 `1535` 任何 slots memset 前检查同 object DECODER/PENDING_DECODER 的 `configuring`，unlock 后 FATAL（`rt.h:23` noreturn），slots/owners 全保留；`1539` unlock 后 `1546-1550` 才做 guest cleanup，D1 的 `_ZdlPv` 在 1571-1575，无 guest 双删；guestcalls 保持无锁。
- **Correct ④** `1394`/`1403-1407`：index 未命中、无 ready/announced 输出记录均 0x1000（`fn-3445b0.asm` 0x344610/0x344624/0x344734）；未添加 0x3445f8→0x360304 的 mode2 无 lease 委派。
- **Correct ⑤** `817-830` 不再写 `asc_*`；input ASC 仍在 `1772-1774` 取 `x->info`（真源 0x9011，见 `docs/native-media.md:70`），非硬编码。
- **Correct ⑥** `855-864`：100c→media0 100b→type 0x4000（`fn-3420f4.asm` 0x342118/0x34212c）；Start 2002、Stop 2003、Reset/其余 1000；Send、AcquireInput/Output、GetInput/OutputBuffer、GetOutputSize、slot17 均先查 impl 再 STK/指针（1142-1161、1242-1250、1281-1288、1314-1326、1351-1363、1425-1436、2871-2889）。
- **Boundary**：未就绪 GetBuffer 仍 100b fail-closed、不改 caller ptr、不释放 owns=1（1316-1345/1353-1381）；flags 2/4→1006；video、async notifications、EOS/drain、SceAudioOut 未接；GetLastError 仅 raw native（1492-1496）。这些是明确未支持，不构成隐瞒成功，也不等于 SDK 完全等价；本复核不替 parent 宣称第一包 ready。
- **Finding**: No issues found. 未发现新 patch 引入 owner/backpressure/nullimpl 回归；硬件与 CG 验收仍待用户。

**Merge verdict: OK**
## Review
范围：工作树当前未提交快照（`watchdog_diff` 1183+/26-）；按指示**未评** `decoder_configure/stop_or_reset/destroy` 三个 moving body；只读，未编译/未上机。

**Correct（有据）**
- 页/表：`movie.c:430-490` 映射 0x04000000/0x1000/type4，16+19 tag，MIME 0x100/0x110/0x120，32×16B desc@0x200，末尾 protect R；`494-504` 每次重读 4 字校验；全页无 host 指针。19 槽名与 `movie-decoder-impl-v1/index.json` 的 19 个 public_names 逐项一致（9→0x344778，10→0x344910，17→0x3449e8，18→0x3445b0）。
- `AcquireInput 1246-1259` 与 fn-344778.asm 同构：先写 `*idx=0xffffffff,*count=0`（0x3447ac/b0），count=空闲-1、空 0x1011。
- `SendInput 1120-1125` STK 映射与 fn-3429d4.asm 0x3429f4-0x342a10 完全一致（pts lo=sp+0/hi=sp+4/flags=sp+8）。
- 槽 17 `2857-2877` 与 fn-3449e8.asm 同构：buffer/media=0→0x100b，format rc≠0 直接返回且不碰 Buffer，再取 Buffer。
- `1463` 与 fn-342690.asm 的 `str r1,[r0,#0x80]; mov r0,#0` 一致（opaque，不猜 events[4]）。
- guest 侧 `699-746`：真实 `_Znwj/_ZdlPv` softlookup、saved/restore Cpu、整段 R|W + view 包含检查；`1332/1370` owns=0，dtor `2056-2066` 从不释放；只写 +0/+4/+0x10/+0x14/+0x20 五字段（等同原 SetRange+SetDataAndCapacity）。
- 实际 data 流：`1215-1218` actual pcm.bytes/PTS；`1195-1200` 0 PCM 不造静音/EOF；`1081-1086` Flush 只清未租借 output；ADTS `1098-1117` 位域与 `native_aac.c:224-246` 校验自洽。

**Finding**
- **P1** `movie.c:1395-1396`：`buffer_format && (output_ready==0||output_announced==0) → MOVIE_STATUS_INVALID`。fn-3445b0.asm 0x344610/0x344624 对“无输出记录/未命中”默认 `mov r0,#4096`（0x1000）；且 0x3445d0-0x3445f8 在 `[this+0x90]==2 && [this+0x28]!=0` 时直接 tail-call 0x360304（内层 format），根本不查输出记录。最小 patch：该分支（含 `index!=0`）改 `MOVIE_STATUS_STATE`；若要贴委派语义，CONFIGURED/STARTED 无 lease 时直接 `media_fill_pcm_locked` 返回 0；槽 17 的 Buffer 读取（1286-1295、1354-1355）仍保持 announced。
- **P2** fallback 次序：`1311`、`1349`、`1417`、`2864-2866` 先 badptr→0x100b，后 decoder==NULL→0x1000；原 public wrapper fn-345b9c/fn-345bb0 是 `ldr r0,[r0,#4]; cmp; moveq r0,#4096; bxeq lr`，在 impl 任何参数检查之前。patch：四处先 `decoder_get_locked`，NULL→1000，再验指针/index。
- **P2** `1316-1318`/`1354-1356`：未 Acquire/未就绪返回 0x100b；原 fn-344910.asm 0x344954-0x344978 返回 0x80000000 并把调用者 Buffer `SetRange(0,0)`+`SetDataAndCapacity(0,0)`。no-copy 已由父授权，仅状态码未证。
- **P2** `824-825,830`：`media_fill_pcm_locked` 把 ASC（asc_value/asc_bytes/asc_valid=1）写进 PCM MediaData，PCM 输出无 ASC 证据＝编缺失字段；patch：此函数不写 `asc_*`。
- **P2** `1470-1480`：GetLastError 只反映 native rc，movie 级 1000/1006 失败后仍 0；原 fn-3449e0.asm 仅 8B `ldr`，字段写入者未证，属未证描述。

**Merge verdict: BLOCK**（1×P1；P2 可与 moving 修复合并处理）
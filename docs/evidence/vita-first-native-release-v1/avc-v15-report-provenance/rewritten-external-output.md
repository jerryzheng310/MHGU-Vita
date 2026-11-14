# v15 两文件只读定点审查（baseline: build/vita-avc-abi-probe-v15/source-before）

结论：**PASS，无 blocker**。v15 对两文件的差异仅为 content 观测新增、v14→v15 名称、main/case_run 的 content 挂点；audio/presenter 调用、ABC 参数/Stop/guard/计数逐段与 source-before 相同。

## 1. 仅 preview
- `content_sample_slot`/`content_note_sample` 调用在 `avc_probe_main.c:1831/1833`，位于 `process_picture` 的 `if (rt->plan->preview)` 块内；`content_log_record` 在 `:1970`，位于 timed present `:1910` 返回 OK 之后；`content_summary_log` 在 `:3411`，在 `preview_run` 之后、`g_phase_abc=1` 之前；`memset(&g_preview_content,...)` 在 `:2615`，仅 preview 初始化。
- source-before 无 `content_hash_words/content_sample_slot/content_note_sample/content_log_record/content_summary_log`；ABC 的 per-AU batch/flush `:2389-2393`、stop/meas 段未改，ABC 不引用任何 content 数据。

## 2. 采样位置与边界
- 顺序：guard `:1667` → meta-mismatch `:1820` 先 return → 采样 `:1831` → present `:1910`。
- 16×4B；`x=(col+1)*960/9`（max 853）、`y=(row+1)*540/3`（max 360）；最大 offset `(360*960+853)*4=1,385,812`，末字节 `1,385,815 < 2,088,960`，且 x<960、y<540；无越界。
- `memcmp(words, g_preview_content.words, sizeof words)` 在 `:1323`，比较真实 16 words/64B，不是 hash；hash 仅 `:1248/:1291` 生成 fp。

## 3. latch / 取消 / 错误
- `shown_records++` 仅在 `content_log_record` 内 `:1380`；该函数仅 `:1970` 在 present OK 后调用；cancel/error 在 `:1910` 后提前 return，不生成 CONTENT 记录。
- `summary_logged` 一次性保护 `:1392-1395`；summary 用 `outputs_seen - shown_records` 报 `sampled_not_shown`，取消/错误不伪 shown。

## 4. 日志长度与格式
按最大字段宽度（%u≤10、%llu≤20、%08X≤8、%llX≤16、kind≤7）计算的实际拼接长度：
- CONTENT 第一行 ≤326B，第二行 ≤263B；
- CONTENT summary ≤593B；
- main CONTENT plan ≤532B；
均 <768B，不是以源码行宽为依据。各 `%` 与实参类型逐项匹配（%u/%llu/%08X/%llX/%s）。

## 5. batch 与成本
- preview `feed_one` `:2384-2388` 不逐 AU flush；phase end `:3190` flush；`log_close` `:1037` 再 flush；ABC `:2391-2393` 保持原 per-AU flush。
- `content_sample_slot` `:1269-1307` 的 sample 时间只覆盖 16 次读 + FNV；CONTENT 记录在其后，`sample_us_scope=read_plus_hash_only`、`log_overhead_excluded=1`，未与 log 成本混淆。

## 6. 未改项
- 与 source-before 对照：audio/presenter 调用相同；ABC `g_case_plans`（A1/B2/C1）`:284`、`PROBE_GUARD_BYTES=4096u` `:154`、`PROBE_STOP_BUDGET=8u` `:158`、stop_drain/meas 相同。
- `tools/vita/build_avc_probe.py` 仅 `:66-67` 的 PROBE_NAME/VPK v14→v15；8 objects、flags、stubs、audio/video sources 不变。
- `_Static_assert` `:169-180` 保留（C11 合法）；Python `_SYS_STDERR/_SYS_ARGV` `:63-64` 及说明保留，未删除/未 ignore。

## 残余风险（非 blocker）
1. `content_note_sample` 在 present 前提交 compared/same_samples/same_run；取消/错误帧会进入这些计数（`shown_records` 不变，summary 以 `sampled_not_shown` 披露）。不是伪 shown，但相等计数不是严格 shown-only。
2. `sample_us` 不含 64B history memcmp/memcpy，只含 read+FNV；token 已写明，非总采样成本。
3. 手动 PS 退出仍可能丢当前 batch 尾；正常/取消/错误路径均 flush，源码已声明。
4. build script 的 boundary 文本仍称 "no decoder buffer is GPU-mapped"，与 main v13 direct-map 叙述不一致；source-before 已存在，v15 未改，属范围外提示。

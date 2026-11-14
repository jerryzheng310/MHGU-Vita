## Result
v13 全部合同修改已落盘：AAC 改为 Create 后按 SDK 返回 `maxEsSize/maxPcmSize` 分配并严格校验、视频直映射增加 `release_payload` 并在 Free 前 Unmap、音频改为独立 pthread 连续供 PCM 且主线程只拉有界 snapshot、main 改为 sorted-ordinal 绝对 deadline/批量日志。所有 C/H 文件通过编辑器静态校验（非编译）；构建/测试/设备运行按合同未执行。

## Evidence

### 完成项（按合同 A-E）
- **A native_aac**：Create 前 `pEs/pPcm=NULL`、`max*=0`（`native_aac.c:477-486`），Create 后 snapshot/log 实际 `wordLength/maxEsSize/maxPcmSize`（`:508`），按 256 对齐分配并绑定（`:547-575`），Decode 不再重写 SDKM max（`:632-637`）。策略：ES 7..64 KiB、PCM 4..8192 且 %4、wordLength 必须 16（`:341-356`）；Decode 严格检查四字段（`:363-379`），零即冲突；ES 尾部按真实容量清零，输出受真实 PCM 容量与 8192 双重限制。
- **B video**：`avc_probe_video_release_payload()` 先 `sceGxmFinish`（`avc_probe_video.c:1871`）再精确查表 Unmap（`:1879-1893`）；成功删记录并使 direct texture 失效，失败保留映射与真实 rc（`:1829-1860`）。main 在 Free 前调用（`avc_probe_main.c:2150-2166`），随后才是 `block_release`（`:2176`）；失败 retain 全部 owner、不再 Free、停止后续 case。shutdown 先 Finish（`avc_probe_video.c:1984`）再只清仍记录有效的映射（`:1994-2008`）。
- **C audio**：独立 `MovieStore` 由 `avc_probe_audio_start(directory,...)` 打开；worker（`avc_probe_audio.c:221-414`）独占 decode/Output，真实 ADTS→decode→Output，0 PCM 计数跳过非 EOF，PCM 必须是整 1024 帧；首提交记录墙钟锚点（`:360`），`written_samples` 仅提交量（`:365`）；正常读完 `Output(NULL)` 记录 rc/duration（`:391`）。finish 轮询 START 后 join（`:795`）；cancel 停供并 join（`:974-986`）；shutdown 先 join 再关 store（`:1027,1089`）。worker 全程不调用 `audio_log`（仅主线程路径 `:84` 及之后）。
- **D main/日志**：预览按输出 ordinal 取 sorted 源 PTS/间隔（`avc_probe_main.c:580-621`），present 前记录 target/wall/tag_diag（`:1573`），present 后计 late（`:1655`）；anchor 未就绪时短等并墙钟 fallback，切换只升不降；输出 tag 仅诊断、`tag_order=unverified_for_pixels`、不重排 RGBA。预览批处理不每 AU flush（`:2036-2046`），1 秒/满批/阶段结束 flush；ABC 保持原 per-AU 行为。新增 `feed_wall_us/wait_us/present/decode/log_flush/unaccounted` 总账并标记组件不可直接相加。
- **E v13**：`avc-abi-probe-v13.log`、`mhgu-avc-abi-probe-v13`、`MHGU-AVC-LoopProbe13.vpk` 已更新（main + builder）。
- **format 属性**：`log_printf`、`avc_vlog`、`audio_log` 均加 `format(printf,1,2)`；v12 的 `declared_ch` 缺参行已随 audio 重写删除，native create 日志中的 `declared_ch` 实参完整。

### 每文件调用次数
- `native_aac.h`：1 次 edit（6 hunks）
- `native_aac.c`：2 次 edit（11 hunks + 1 hunk 文字修正）
- `avc_probe_video.h`：2 次 edit（第 1 次 partial：4 hunks 中 3 成功、1 未找到；第 2 次 1 hunk 修正）
- `avc_probe_video.c`：2 次 edit（第 1 次整调用被拒 0 应用；第 2 次 8 hunks）
- `avc_probe_audio.h`：1 次 write
- `avc_probe_audio.c`：1 次 write + 1 次 corrective edit（3 hunks）
- `avc_probe_main.c`：4 次 edit（31 hunks；rt 修正 2 hunks；batch/sorted 3 hunks；文字 2 hunks）
- `tools/vita/build_avc_probe.py`：1 次 edit（2 常量 hunks）

### partial/静态失败与 fresh 快照授权链
1. `avc_probe_video.h` partial（3/4 应用）→ 快照 `build/vita-avc-abi-probe-v13/header-partial-before/manifest.json` → GO 后 1 次修正。
2. `avc_probe_audio.c` 整写后 13 个 LSP 机械错误（非编译）→ 快照 `audio-rewrite-before-correction/manifest.json` → GO 后 3-hunk 修正。13 条原文/来源：L383/L385 `stop` undeclared；L432/L436/L496/L853/L1013/L1093/L1096/L1099 `store_open` 成员缺失；L678/L679/L680 `wall_anchor_*` 成员名不一致。
3. `avc_probe_main.c` 31-hunk 后 3 个 LSP 错误：L2584 两次 “CaseRuntime is not a pointer / not assignable”、L2599 同类 → 快照 `main-before-correction/manifest.json` → GO 后仅 `rt.preview_cancel` 修正。
4. main 自审发现漏改 `feed_one` 每 AU flush 与 tag 选 PTS → 快照 `main-before-batch-fix/manifest.json` → GO 后 3-hunk 修正。
5. 文字一致性修正（`zero_means_not_reported`、`audio_clock`、sorted comment）→ 快照 `before-wording-fix/manifest.json` → 两文件各 1 次精确 edit。

### 明确未实现/不保证
- 无精确 A/V 同步：`sync_basis=submission_wall_anchor playback_latency_unknown=1`；anchor 是首次 Output 提交墙钟，非播放位置。
- `written_samples/written_us` 仅为已提交 Output，不是 played；未使用 `GetRestSample` 作时钟。
- gapless 未实现：`skip_samples/discard_padding` 仅累计诊断，未裁剪样本。
- 输出 tag 顺序未验证像素关联；未按 tag 重排 RGBA；sorted PTS 仅作按 ordinal 的预览排程。
- 未构建、未测试、未设备运行；真实 `maxEsSize/maxPcmSize/wordLength` 仍需设备日志确认，若超出策略范围会按设计拒绝。
- `avc_probe_video.h` 仍有 “v12 tries” 版本字样（仅文字，未再改盘）。

## Open questions
none
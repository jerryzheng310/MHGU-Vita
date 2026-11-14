## Result
v15 最小内容观测已落在两个允许文件：preview 每个真实输出在 guard/meta 通过后、timed present 前，用 16 次 4 字节 memcpy 读取固定 8×2 内点，64 字节按显式 little-endian 字节序做 FNV-1a64；latch 成功后打两行 CONTENT（16 个原始 word），main 在 preview 返回后打唯一一条 CONTENT summary，ABC/音频/presenter/节奏/Stop 预算未改。版本串、日志路径和 VPK 名已改为 v15。唯一未决项是 pi-lens 对新加两条 `_Static_assert` 的 reserved-namespace 误报；按每文件一次 edit 的契约未做第二次编辑，需 freshGO 决定是否清理。

## Evidence
**改动文件与行号**
- `src/platform/vita/avc_probe_main.c`
  - `:122` `PROBE_LOG_PATH ... avc-abi-probe-v15.log`；`:3258` `PROBE mhgu-avc-abi-probe-v15 started`
  - `:137-152` 8×2 grid + FNV 常量；`:169-180` static asserts；`:206-225` `ContentStats`；`:371-373` `g_preview_content`
  - `:1245-1420` 五个函数：`content_hash_words`、`content_sample_slot`、`content_note_sample`、`content_log_record`、`content_summary_log`
  - `:1793-1817` 局部 16-word 记录；`:1827-1834` 采样调用；`:1966-1972` latch 后 CONTENT；`:2613-2615` case_run preview 初始化重置
  - `:3287-3299` 启动 CONTENT plan；`:3411` summary 调用点
- `tools/vita/build_avc_probe.py:66-67`
  - `PROBE_NAME = "mhgu-avc-abi-probe-v15"`
  - `PROBE_VPK_NAME = "MHGU-AVC-LoopProbe15.vpk"`

**关键片段**
```c
/* avc_probe_main.c:1282-1288 */
uint32_t x = ((col + 1u) * PROBE_FRAME_WIDTH) / 9u;
uint32_t offset = (y * PROBE_FRAME_WIDTH + x) * PROBE_PIXEL_BYTES;
memcpy(&words[i], payload + offset, sizeof words[i]);

/* :1827-1834 */
content_fp = content_sample_slot(slot->payload, content_words,
                                 &content_sample_us);
content_same = content_note_sample(content_words);
content_run = g_preview_content.same_run;

/* :1966-1972 */
content_log_record(g_preview_ordinal, au_index, kind, frame_pts,
                   pts_upper, pts_lower, content_fp, content_words,
                   content_same, content_run, content_sample_us);

/* :1970 CONTENT line fields */
ordinal=%u au=%u kind=%s ordinal_source_pts_us=%llu
tag_upper=%08X tag_lower=%08X tag_diag=1 fp=0x%llX
same_samples=%u run=%u sample_us=%llu words0-7=...
/* second physical line: words8-15 + sample_equal_not_fullframe=1 */

/* :1401 summary */
outputs_seen=%u shown_records=%u sampled_not_shown=%u compared=%u
same_samples_count=%u same_sample_run=%u max_same_run=%u
sample_total_us=%llu max_us=%llu algorithm=fnv1a64_over_64_raw_bytes
hash_byte_order=little_endian_word_bytes
fullframe_equal=not_claimed pixel_order=not_claimed lcd_picture=not_claimed

/* :3411 */
preview_outcome = preview_run(store, directory);
content_summary_log();
g_phase_abc = 1;
```

**每文件 edit 调用次数**
- `avc_probe_main.c`：1 次 edit 调用，14 个不重叠 entry；工具返回 `Successfully replaced 14 block(s)`。
- `build_avc_probe.py`：1 次 edit 调用，1 个 entry；工具返回 `Successfully replaced 1 block(s)`。
- 未发生第二次编辑。

**静态检查真实结果**
- pi-lens：`STOP` 于 `avc_probe_main.c:177/179`，将新加的 `_Static_assert` 识别为 reserved namespace；这是误报（`_Static_assert` 是 C11 关键字，同文件 `:169/:172/:174/:176` 已有 4 处相同用法）。按契约未改。
- grep：`^.{769,}$` 无匹配，源码无超过 768 字符的行；所有新符号均存在且仅一处定义。
- 手工校验：x=`106,213,320,426,533,640,746,853`；y=`180,360`；最大 offset=`1,385,812` < 960×544×4=`2,088,960`；16×4=64 字节；`memcmp` 长度=`sizeof g_preview_content.words`=64 字节 = 16 word。
- 未运行编译器/构建/测试/git/设备（任务禁止），因此没有二进制或运行时证据。
- 日志单行最大长度估算（含 20 位 uint64）：sample=`~315 B`，sample-words=`~254 B`，summary=`~591 B`，startup plan=`~538 B`，均 <768。
- 日志总量估算：每输出两行约 `569 B`；1088 输出约 `619 KB`，1535 输出约 `873 KB`，另加既有日志行。

**不能证明**
- 16 点样本相等 ≠ 整帧相等；纯色/低纹理区域可能使不同帧样本碰撞。
- 不能证明 H.264 POC、B 帧/像素显示顺序、返回 tag 与像素的关联、GXM 纹理缓存行为、scanout 或 LCD 最终画面。
- `sample_us` 只覆盖 16 次读取 + FNV 哈希的 wall-clock 时间，不是 decode/present 时长；CONTENT 日志开销在 `feed_wall_us` 中，但未从 `sample_us` 中扣除。
- 未做 cache maintenance，不声称 CPU 回读与硬件写回的一致性超出 payload 本身配置。
- 本轮无编译/上机证据，不能证明能构建或设备上能运行。

## Open questions
freshGO：pi-lens 对 `avc_probe_main.c:177/179` 两条新增 `_Static_assert` 报 reserved-namespace。选项：(a) 接受该误报；(b) 授权一次额外 edit 删除这两条可选 static assert（功能代码不依赖它们）。未获 freshGO 前不进行第二次编辑。
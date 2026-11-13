## Result
第二次 edit（session.jsonl L85 调用、L86 结果，toolCallId `call_00_24NSNwBzfFaKEiMGq0zC7664`，path `/root/MHGU-Vita/src/platform/vita/avc_probe_main.c`，唯一 hunk）逐字：

oldText:
```
_Static_assert(PROBE_AU_MAX > 2u, "last-two EOS accounting needs two AUs");
_Static_assert(AVC_PROBE_VIDEO_FRAME_BYTES == PROBE_FRAME_BYTES,
               "cached scan copy must be one full presenter frame");
```
newText:
```
_Static_assert(PROBE_AU_MAX > 2u, "last-two EOS accounting needs two AUs");
```
目标行：`firstChangedLine:129`；patch/diff 为删 `-129 _Static_assert(AVC_PROBE_VIDEO_FRAME_BYTES...`、`-130 "cached scan copy...`。
工具状态：`isError:false`，`"Successfully replaced 1 block(s)"`，`"✓ C/C++ clean · 447ms"`。

其它写入/执行：全程仅 3 次 edit 调用——main 首写 25 块（`call_00_1G9…`，结果带 STOP L129）、builder 1 块（`call_00_uvT…`，5 条既存）、main 二写如上；另开头 1 次只读 `wc -l`（已报），无其它编辑/compile/test/Git/network/helper/临时文件。

first-edit SHA/mtime **从未捕获=unknown**；没有实际字节副本，session 的 read 文本不能当快照。

## Evidence
- 读取 `/root/.pi/.../run-0/session.jsonl` L85–L86（tool call + toolResult + patch/diff）。

## Open questions
none
## Result
- 现有日志不能判定 SceAvcdec 输出是显示序还是解码序；只证明输出 tag 顺序=喂入顺序（523/523，首帧 au2 带 au0 tag，约 2 AU 延迟），即相对喂入没有重排。若喂入是解码序则输出即解码序，反之则显示序；现有证据不足以判定喂入序。喂入本身已有 241 次 PTS 倒退，故 240 次输出倒退是继承，不是新增 B 帧乱序；preview 像素审计关闭，输出 PTS 不能作像素排序证据。
- 公开材料未见“PTS 90k 回关联”承诺；90k 是 probe 自定。SPS 虽为 reorder2，也只是码流事实，不证明输出/像素序。最小安全方案：暂不按标签重排；固定名义帧间隔+绝对 deadline；播放日志分批；直接映射增加 release 接缝；音频独立线程+played clock。
- 现有代码在 `case_cleanup` 释放 out0 后才 shutdown unmap，必须修；若将来 POC 证实需重排，再用 4 个真实 RGBA 槽（8MiB）+水位+Stop drain，绝不只排标签或覆盖未呈现槽。

## Evidence
M=`src/platform/vita/avc_probe_main.c`；V=`.../avc_probe_video.c`；A=`.../avc_probe_audio.c`；L=`debug/avc-abi-probe-v12.log`。

- L:119-122：au2 `numOut=1`，OUT `pts=0`（au0 tag）；523 个输出 tag 与 feed tag 逐项相等；feed 526 条有 241 次倒退、PLAY 523 条有 240 次。M:1173-1177、1204-1208 明确 `audit=off/changed=unknown`。→ 输出未改变喂入序，PTS 仅 tag 诊断。
- M:71-74 自述 90k 是 probe 映射；Moonlight `vita.c:446-507` 传 `0xFFFFFFFF` 且不读 `info.pts`；Vita3K `SceVideodecUser.cpp:335-360` 的 get_pts/Stop 是 HLE；公开材料无 SDK 承诺。URL: https://raw.githubusercontent.com/xyzz/vita-moonlight/701a8e7f/src/video/vita.c
- `docs/evidence/.../movie-avc-sps-v1/movie05.json:36` `max_num_reorder_frames=2`；README:21 全 10 片 32915 AU 均 reorder2；不能据此直接重排。
- 时序：M:533-585 用 sorted next 算 interval，M:1307-1325 累加 deadline；L:7887 avg decode 2444us/present 14546us，2 late worst 13306us。CFR 建议用 `clip_duration/expected`（或验证后的显示序 PTS 差）做绝对 deadline，wait 后重算 late，flush 计入；tag unknown 的 fallback 用输出 ordinal，2 AU 延迟下会错配。
- Unmap：M:1917-1924 free out0，M:2332 调 cleanup，M:2491 才 shutdown；V:1903-1907 原文“frees the out0 memblock ... before this shutdown runs”，V:1911 才 unmap。加 `int avc_probe_video_release_payload(const void *rgba)`：先 finish、精确查表 unmap；`block_release` 前调用，rc!=0 跳过 free、retain owner、clean=0。
- 重排：4 槽×2MiB=8MiB，水位保留 3 帧，按 POC 而非 PTS 选最小；满槽不得覆盖，错误则 stop；Stop 后 drain 队列再 present，计数仍 1533+2。优先轮换 decoder 输出 buffer；ABI 不接受换指针才复制。
- 日志/音频：M:1805-1814 每 AU flush；preview-only 改 64KiB 批，75% 或 wait slack 时 16KiB 分块 flush，end/stop 全 flush，ABC 不动；summary 加 `feed_wall/wait/log_flush/unaccounted`。A:452-465 `written_samples` 在 Output 后累加，A:496-498 固定 21333 lead；应改独立 audio 线程+有界队列，`played_us` 由 `sceAudioOutGetRestSample`+墙钟锚点实测，audio 线程独占 port，video 线程只读 clock，target 单调不回退，不假定固定延迟。L:92 `aac-open result=5 stage=6`，audio 不可用。

## Open questions
- 待定：先补 movie05 全 AU 的 POC 离线对照，再决定是否上 8MiB 重排队列；当前证据不足以批准按 PTS 重排。
## Result
已新建 `/root/MHGU-Vita/build/vita-avc-content-v15-analysis/analyze.py`，实现有界离线对照：校验 ZIP/manifest/SHA，抽取 `video.h264`，用 ffmpeg 流式读取前 120 帧 RGBA 960x540 并抽取相同 16 点特征；同时对 87 条 CONTENT 样本做全字节/RGB/通道置换的 exact match 与 RGB L1/L2 最近邻、候选集、第二距离/差距，并独立解析 `clip.idx` 前 120 条 PTS/DTS、构建显示序与 raw tag→display index 映射。脚本输出 alpha、unique/ambiguous/unmatched、前后回退、tag-pixel 一致性、来源 SHA、ffmpeg argv/rc、限制与 claim gate；失败即停，不伪造 PASS。未运行脚本或 ffmpeg。

## Evidence
- 新建写入：`write` 1 次；随后同一文件 `edit` 1 次（一次调用内 3 处替换），总计 2 次文件写/改；未写其他文件。
- 脚本路径：`/root/MHGU-Vita/build/vita-avc-content-v15-analysis/analyze.py`，静态回读覆盖常量/路径、日志解析、manifest/ZIP 校验、clip.idx、ffmpeg、匹配、统计、报告与 main。
- 只读核对：`manifest.json` 的 ZIP SHA `d77b...`、video SHA `7c16...`/22607978 B、clip.idx SHA `eeb0...`/252128 B、96/64 字节记录布局与 `movie_store.h`、`vita_movie_store.py:29-32` 一致。
- 输入边界：只读 `docs/evidence/.../avc-abi-probe-v15.log`、资源 ZIP 的 `video.h264`/`clip.idx`、同目录 `manifest.json`、`/usr/bin/ffmpeg`。运行时只在新 `--out` 写 `video.h264`、`ffmpeg.stderr`、`analysis.json` 或 `failure.json`。
- 未做：未运行 `analyze.py`/ffmpeg、未构建/测试/git、未改游戏代码或资源、未建测试夹具/工程、未解析完整 H264 POC/全部 1535 AU、未宣称 LCD/整帧/POC 等价。
- 说明：上下文读取期间发生过一次无副作用的 `true` 空 shell 调用（无输出、未影响文件）；这是本次唯一一次 shell 调用，特此披露。

## Open questions
none
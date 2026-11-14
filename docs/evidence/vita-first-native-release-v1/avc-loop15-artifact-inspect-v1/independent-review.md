## Result
PASS（无 blocker）。v15 的 content 观测仅存在于 preview 路径；guard/meta 后至 timed present 前只读取 16×4=64B，且 offset 最大 1,385,812、末字节 1,385,815 < 2,088,960；内容相等性用 64B memcmp 比较真实 samples，hash 只用于 fp。CONTENT 记录只在 present 成功返回后生成，取消/错误 summary 不伪 shown；新增日志实际最大拼接长度 326/263/593/532B 均 <768；ABC 参数、Stop、guard、计数、audio/presenter 调用与 source-before 逐段一致。

## Evidence
- 只读检查两文件及 `build/vita-avc-abi-probe-v15/source-before/{avc_probe_main.c,build_avc_probe.py}`；未构建、未测试、未改源码、未执行 git。
- `avc_probe_main.c:1667` guard → `:1820` meta 拒绝 → `:1831/1833` 采样/比较 → `:1910` present → `:1970` CONTENT record；`shown_records++` 仅在 `:1380`；summary 仅在 `:3411` 一次。
- `:1323` `memcmp(..., sizeof g_preview_content.words)` =64B；`:2384-2388` preview 不逐 AU flush，`:3190`/`:1037` 收尾 flush；ABC `:2391-2393` 未改。
- `grep` 证实 source-before 无五个 content_ 函数；build script 仅 `:66-67` v14→v15，八个 objects/audio/video sources 未变。
- 报告已写入 `/root/.pi/agent/sessions/--root-MHGU-Vita--/subagent-artifacts/13be991c-9183-4a0a-a84f-8477e7a72d09_heavy_output.md`。

## Open questions
none
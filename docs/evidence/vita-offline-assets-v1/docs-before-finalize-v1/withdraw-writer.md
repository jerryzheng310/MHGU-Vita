## Result
已按快照实际字节逐文件一次性还原 `src/aot/runtime/fs.c`（75511→73059 B）与 `tools/vita/gen_game.py`（87862→87749 B）；修改前 fresh SHA 与 manifest 完全一致，修改后 SHA/cmp 与 `build/vita-mainline-return-v1/mainline-source-before` 副本一致。未运行任何构建/生成/测试/lint，未动 aot_main、gxm_scene、romfs.c/h、WIP/refs/debug。

## Evidence
- 修改前 fresh：fs.c `664bc550…8920` (75511 B)，gen_game `5a5402ba…6126` (87862 B)，等于 `build/vita-offline-assets-v1/before-policy-change/manifest.json`。
- 每文件一次 `cp` 快照后：fs.c `2ed2cb5e43a79dbc316650f2c6cab150f93d47b0c48dd3fb6a4e6e26719a5381` 73059 B，`cmp` 输出无差异（FS_CMP_OK）；gen_game `7210429bff431273dbfe5fecf4c5e83e63ac7eba87dfa3bf69ab0a9bd498899a` 87749 B，`cmp` 无差异（GEN_CMP_OK）。
- manifest 15 项复核：仅 fs.c、gen_game.py 与 AGENTS.md 不同；aot_main `83592688…1f82`、romfs.c `e981d28c…5690`、romfs.h `0ded5754…cb27` 与 manifest 相同（未动）。
- `gen_game.py` 唯一 “RomFS” 命中为第 823 行说明文本，无 romfs.c/h 源/头条目；fs.c 保留 `romfs layer deleted`/`unsupported`/`refusing`（1040/1169/1596/1624/1820/1829/1846 行），仍如实不支持。
- 无 build 进程；`git status` 中两项为 M，其余为既有 WIP。

## Open questions
none
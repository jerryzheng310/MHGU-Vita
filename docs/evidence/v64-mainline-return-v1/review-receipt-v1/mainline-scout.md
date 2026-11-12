## Result
`rt_boot_start` 是进程内一次性启动：复制四路径、真实 `sceAppUtilInit` 一次、静态 gamelib/loader/kernel/dispatch/fsRoots/time/input/NPDM，最后由 `kernel_run_main` 用 detached pthread 启动原 `nn::init::Start` 并立即返回；返回 OK 只表示原 Native 线程已 launch，不代表 SDK/UI/CG。切回边界必须是 production whole-archive link 中的监管循环：轮询 `rt_boot_query` 到 `main_finished`，`rt_boot_release` 遇 BUSY 重试，确认 `RELEASED`/无 owner/无 NPDM 后才返回；不能在调用后直接 exit，也不能在 `--diagnostic-scene` 轻量 link 里强塞 gamelib 表。真正 CG→菜单链上最前置的实际阻塞是 **fsp-srv RomFS storage**（`fs.c` 现拒绝 200/203/202），它先于媒体/音频/菜单图形；本轮唯一建议是把已审阅的 RomFS storage 与生产启动入口接回（5 文件），不是先做媒体或 NVN。

## Evidence
- `boot.c:158-250`；`kernel.c:782-789` 的 `kernel_run_main` 只 `pthread_create` detached；`boot.h:36-51` 明确 OK≠SDK/UI/CG。
- `fs.c:1615-1625` 忽略 `romfs_base`，`fs.c:1817-1831` 对 200/203/202 直接 `FS_IO_ERROR`；原版自己的 shader/arc/BGM 读取会先撞这里。
- `movie.c:1-7` 17 个 `nn::movie` 强导入仅侧表、不解码；`nvn.c:1-30` 75 入口只记录、无 `nvnQueue*/Submit/Present`；`src/aot/hle/audio.c` 不存在（`wc` 报 No such file）。
- `gen_game.py:252-260` production 与 diagnostic 共用 `aot_main.c`；`:1121-1145` production=whole-archive；`:1336-1390` 只有 diagnostic 做符号闭包。`docs/status.md:28,40-52` 记录当前入口仍是 `gxm_scene_show`。
- 可复用：启动链、静态 gamelib、loader/kernel/dispatch/fs/time/input、GXM context/draw；已审阅生产入口见 `docs/evidence/static-native/engine-entry-chain-v1/aot-production-entry-final-review-v4/.../aot_main.c:1-140`（140 行）；RomFS 见 `.../aot-fs-final-review-v2/.../fs.c:79-130,1624-1668` 与 `romfs.c`（632 行 Vita 适配版）。
- 三项排序：严格说 RomFS 最前置；若只看你列的三项，媒体解码最先（CG 先开 Extractor/Decoder），但 CG 要可见还需 NVN 实时提交/着色器翻译，当前 `nvn.c` 没有；音频在媒体包之后，菜单场景提取在 CG 之后。

**本轮唯一任务（5 文件，非日志/探针）**：`aot_main.c` 用 `#if MHGU_DIAGNOSTIC_SCENE_LINK` 保留场景 main，`#else` 走监管循环（复用 `aot_log`，保留 `mhgu_aot_log_line`/`mhgu_etc1_progress`，否则 whole-archive 的 scene/etc1 对象缺符号）；`fs.c` 加回 IStorage 与 200/203；恢复 `romfs.c/h`；`gen_game.py` 加 source/header 与 production 符号检查。

**交叉编译验收**：
1. archive 415 对象、rc0、零警告、gid 仍 `7a0d2ff5f685605a`、ABI1、无 interp/JIT，`romfs_open/read/size/file_at/host_path` 已定义。
2. production link rc0、whole-archive、`main→rt_boot_start`、`mhgugame_tables` 已定义、strong U=0、services 40B、hle_impls 560B、`.ARM.exidx`>0。
3. `--diagnostic-scene` link rc0、`main→gxm_scene_show`、`mhgugame_tables`/`_block_*` 不出现。
4. `fs.c` 200/203 返回真实 storage，202 保持显式 unsupported；无假成功。

## Open questions
- 媒体解码后端（FFmpeg 交叉编译 vs SceAvcdec 硬解）是下一任务的依赖选择，本轮 RomFS 不涉及。
- 无设备日志，音频/媒体/NVN 三者谁先报错仍未实机证实；以上按源码依赖排序，不当作设备结论。
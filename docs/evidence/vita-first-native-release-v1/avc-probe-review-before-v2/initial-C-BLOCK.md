## Review

**Correct（已核实，均可对上需求）**
- 依赖/接口对得上本机 SDK：`SceAvcdecPicture` 0x64 字段（`framePitch/frameWidth/frameHeight/horizontalSize/crop/opt/pPicture[2]`、`info.pts/numUnitsInTick/timeScale/fixedFrameRateFlag`）全部存在（`/usr/local/vitasdk/.../psp2/videodec.h:108-181`）；`SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW`、`SCE_O_EXCL`、`SCE_S_ISDIR`、`SCE_SYSMODULE_AVCDEC=0x54`、`SCE_SYSMODULE_ERROR_UNLOADED` 均在本机头里。
- 布局/尺寸：`4096+2088960+4096==2MiB` 由 `_Static_assert`（108-111）锁死；`slot_prepare`（585-601）每次调用都重设 pitch=960 pixels、coded 960×544（visible 540 只做日志/校验用），并在 `decode_call` 顶部每 AU 重设（786-793）。
- 假 Stop 检测链完整：调用前 canary/sentinel 重置 → `slot_guard_ok` 前后 4096 guard（613-642）→ `slot_scan` 变更字数为 0 即 `zero_write` 失败（779-787）→ 元数据 `meta_bad`（755-767）→ 1535 tag 精确多重集 `unknown/duplicate/extra/missing`（455-573）。`numOut>numElm`、`pPicture[]/numOfElm` 重写、`pPicture[0/1]` 被改写都在用之前拦下（806-845）。
- 资源/路径自洽：asset 证据（`avc-probe-assets-v1/result.json:8`）显示 zip 恰好 4 项，含 `data/native/probe-avc-v1/catalog.bin`（MVMC 1 条、176B）+ 原 `clips/<sha>/clip.idx|video.h264|audio.aac` 逐字复制；`movie_catalog_lookup` 返回 root 拼接的绝对目录（`movie_catalog.c:511-521`），与 `PROBE_KEY`、`PROBE_ROOT`、`probe-avc-v1` 一致；`clip.idx` 记 960×540、1535 AU（bake manifest `video.width/height`），正合 main 的校验（1410-1425）。`movie_store_read_packet` 只有 `capacity>=size` 门槛（`movie_store.c:661`），`PROBE_ES_CAP=379810+64` 与 `+64` 清零不越界（919-921）。
- 失败语义：Delete→Term→free 顺序、Delete/Term 失败 `retain_flags` 后 `return 0` 不再 free（1040-1100），`!clean` 即 `g_stop_all`（1276-1280）；回压只停止喂流不重试（947-956）；Stop 预算 8 次为安全上限（999-1015）；每 case `memset(&rt,…)`/`memset(&rt.meas,…)` 重置 seen/owner（1140-1149、1236）。UID/handle 用 `uid<0`/`owned`/`decoder_created` 判有效性，不把 0 当无效（331、337、1197）。日志 `O_CREAT|O_EXCL|SCE_O_WRONLY`、fd 用 `g_log_open` 而非 `fd>=0`、部分写只保已写前缀（206-266）。

**Finding: P1** — `src/platform/vita/avc_probe_main.c:335-344`：GetBase 失败分支里 `free_rc = block_release(block, tag);`（338）当场释放；`block_release`（296-300）失败时保留 `owned=1` 并返回 rc，随后 `block_alloc` 把错误上抛，调用方 `case_run`（dpb/out 失败路径）必然进 `case_cleanup`，于是对同一 uid 再发一次 `sceKernelFreeMemBlock`（1090-1104）。这既是“GetBase 失败 ownership 保留”之外的自作释放，也是对失败原生调用的重试，违反本轮“NegativeSDK 立即停、只 cleanup 不重试”。最小修：删掉 338-341 的 `free_rc`/`block_release` 与 `free_rc` 声明（295），base 失败只写日志后 `return rc;` / `return -1;`，释放交给唯一一次 `case_cleanup`。

**Finding: P2** — `1480-1502`：store/catalog close 的 rc 只写日志，`overall` 已在 1467-1475 定完，close 失败仍可 `overall=0` 退出。不强 free 已满足，但判词/退出码不含该失败。最小修：记录 close rc，失败时 `overall` 抬到 2 或写进 SUMMARY 行。

**Finding: P2** — `206-224`/`241`：`g_log_failed` 后所有日志静默停写，探针仍跑完三组 case，无 stdout 提示，只能靠缺尾部 `PROBE done` 推断。最小修：首次置位时 `sceClibPrintf` 一次。

**解释性提醒（非缺陷）**：`972-975` 让 zero-size AU 复用刚提交 AU 的 90k tag。若硬件对空 AU 回显“本次调用”的时间戳而非图片自身时间戳，case C 会出现 benign 的 duplicate/missing；`OUT ... kind=zero` 行足以区分，但不要据此直接判“drain 坏”。

**未证硬件边界**：`sceAvcdecDecodeStop/DecodeAvailableSize` 仍是 extern 候选（本地头无声明），AvailableSize 语义（余量 vs 其他）只能靠实测 `AVAIL` rc；pitch×544×4 是否恰为解码写入范围、`frame.opt` alpha/csc 是否需设、DPB 必须 ≥frameMemSize 及 1MiB 取整、Stop 是否真是最后两帧来源，均无本机证明。本次仅静态审阅，未编译未上机；编译与三组实机结果由父会话/用户确认。

**Merge verdict: BLOCK**（仅 P1 需改一处：`338` 起的 base-fail 内释放）。
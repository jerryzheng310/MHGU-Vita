## Result
按最新 steering，已在第一次 edit 后立刻停止：仅 `src/platform/vita/gxm_scene.c` 被修改（一次 edit，27 个 replacement block，+199/−25 行，现 SHA `b58f41b3…`，189,390 B）；`gxm_scene.h` 与 `aot_main.c` 完全未动（SHA 仍为 manifest 值）。因此已落盘的 `gxm_scene.c` 同时包含现被撤回的 stencil/ViewportEnable/RegionClip 写入和 ColorSurfaceSetClip/guard；未做第二次 edit、未 rollback，等待父 fresh 盘面 GO 精确撤除。

## Evidence
- 修改前 SHA 与 manifest 逐字节一致：`gxm_scene.c c4a4db75… / 178,760`、`gxm_scene.h b3abb342… / 16,970`、`aot_main.c 2d110260… / 10,398`。
- edit 工具返回：`Successfully replaced 27 block(s) in src/platform/vita/gxm_scene.c`。
- 修改后：`gxm_scene.c b58f41b387a08dbb25b176f3ef62171cfd806a486242230d42a3fd9eeb9b794c 189390 1794465511`；`gxm_scene.h`/`aot_main.c` SHA、bytes、mtime 均未变。
- Draw 计数：唯一 `sceGxmDraw` 在 wrapper `gs_draw_submit` 内（1932）；7 个实际调用点均已换成 `gs_draw_submit`（2080/2192/2296/2304/2479/2593/2655），`gs_draw_report`（1943）在帧 0/60 输出。
- 保留的目标 hunk：4 ring type 3322–3328（三个 VDM/VERTEX/FRAGMENT/USSE 均 `USER_RW_UNCACHE`；HOST 3320 仍 `USER_RW`）、契约日志 3335–3348、context ptr 3368、ProgramCheck 3542/3555、USSE 日志 3661/3666、结尾措辞 3989。
- 现存但已被本轮撤回的 hunk：stencil/ViewportEnable/RegionClip 2823–2840；ColorSurfaceSetClip 3789 与 post-read/guard 3790–3808（init GetClip/IsEnabled 3785–3787 也在同一块内）；对应 v59 注释 149–154/159–160、`s_common_state_logged` 全局 470 与 reset 3305。
- `aot_main.c` 仍是 `diagnostic-v58` 和 `native scene shown`；`gxm_scene.h` 仍无 v59 段落；版本 59 尚未收口。未运行 compile/test/lint/Git/network/download/cleanup；只做了 sha256sum/stat/diff/grep 只读检查。

## Open questions
需要父 fresh GO 后仅做一次精确 removal edit：删除 stencil/ViewportEnable/RegionClip 写入（2823–2840）及其注释/reset（145–160、470、3305）；colour clip 仅保留 init GetClip/IsEnabled 记录，删除 SetClip、post-read 与 mismatch guard（3789–3808）。随后若仍在范围内，再单独更新 `gxm_scene.h` 与 `aot_main.c` 到 v59。当前未采取任何动作。
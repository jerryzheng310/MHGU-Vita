# 内存预算探针 VPK（下一步待建）

目的：在真机上测「这台 Vita 能给这个应用多少内存」，不拷 12.3 GB 资源，不跑游戏逻辑。
产物只要一个几十 KB 的 VPK + 一份文本报告，用户把报告放进 `/root/MHGU-Vita/debug/` 即可。

## 探针要测的四组数（全部走真实 SDK，返回码按名+码打印）

1. `sceKernelGetFreeMemorySize` → `size_user / size_cdram / size_phycont`（先填 `info.size = sizeof`）。
2. **最大可分配连续 USER_RW 块**：对 `SCE_KERNEL_MEMBLOCK_TYPE_USER_RW (0x0C20D060)` 做二分
   （1 MB 步进到失败再二分），每次成功立即 `sceKernelFreeMemBlock`；打印成功上界与失败下界。
3. **游戏的真实请求**：依次尝试 `500 MB`、`891,289,600 B`、`64 MB`，逐个打印结果码
   （预期真机与 Vita3K 不同；`0x8002710B = SCE_KERNEL_ERROR_NO_MEMORY`）。
4. `param.sfo` 里声明的堆/分区值（编译期常量打印即可），用于解释 1 与 2 的差额。

## 输出（两个通道，都不依赖 GXM）

- **屏幕**：复用 `src/platform/vita/res_screen.c` 的 CPU 帧缓冲文字路径（已验证可在无 GXM 下工作），
  显示上述四组数，便于拍照读数。
- **文件**：写 `ux0:/mhgu_mem_probe.txt`（文本，几十行），取回后放 `/root/MHGU-Vita/debug/`。

## 已知现状（避免重做）

- `src/platform/vita/probe/` 只剩构建产物（`probe.vpk/.elf/.velf`、`param.sfo`、`*.o`），**源码不在了**，
  所以探针要重新写；打包入口看 `tools/vita/build_runtime.py` 与 `check_artifacts.py`。
- 内存桥接里已有真实调用可参考：`src/platform/vita/aot_memory.c:685` 调 `sceKernelGetFreeMemorySize`，
  文件头注释列了 memblock 类型与属性常量。
- 不要动 `aot/aot_memory.h`（会改 `gamelib_id` 并触发整档重建）；探针是独立可执行文件，与游戏归档无关。

## 之后（拿到真机数才能定）

- 稀疏池的目标容量与是否需要逐出：按真机 `size_user` 实测值定，不再引用 Vita3K 的 248,512,512。
- 主线顺序不变：稀疏提交切片 1（`mhgu_aot_reserve` + 64 KiB 块目录 + 首写落盘）→ NVN 经 `native_gxm` 出首帧
  → CG/菜单/存档/建角/村（0/5）。

## v2 实况（提交 67c5df9）

- v1 装机后 `ux0:` 没有 txt：失败只进控制台日志，真机看不见——这是 v1 的设计缺陷。
- v2 因此：写盘按 `ux0:/` → `ux0:/data/MHGU00045/`（先 mkdir）→ `urfs0:/` 依次尝试并把每个结果记进报告；
  同时用 `res_screen_show_lines()`（`res_screen.c` 新增，像素来自 `res_screen_font.h`）把关键数字画屏并保持 15 秒供拍照。
- 产物：`build/memprobe/probe-v2/mhgu-memprobe.vpk`，37,294 字节，SHA-256 `1fd2aea8…`，TITLE_ID 仍为 MHGU00045（覆盖安装 v1）。

## v4 实况（提交 29b3f9a）

- 真机「黑屏数秒后回 LiveArea」的根因是画字函数自己的范围判断写反了：
  `if (ch < FIRST || (unsigned)ch < FIRST + 96) return;` 对任何可打印 ASCII 都成立，于是每行一个字都不画。
  现改为「只在 32..127 内才画」。
- 帧不再固定停 15 秒：`rs_wait_start()` 用 `sceCtrlReadBufferPositive` 等 START（上限 120 秒），
  读不到手柄就退化成整段保持，返回码进日志。
- 写盘候选从 3 条增到 4 条，加入 `savedata0:/`（普通 title 真正有写权限的设备）；
  本 SDK 没有 `sceAppUtilGetAppSaveDataRootPath`，所以不猜路径，只按设备名试并记录每条返回码。
- 产物：`build/memprobe/probe-v4/mhgu-memprobe.vpk`，41,847 字节，SHA-256 `31403b90…`，TITLE_ID 仍 MHGU00045。

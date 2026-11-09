# 主线续接点（压缩上下文后从这里开始）

## 已锁定的决定（不要再讨论，直接执行）

1. **预算**：运存 256 MiB（启动空闲 232.6 MiB）、显存 CDRAM 112 MiB。均来自真机崩溃转储 `BUDGET_INFO`。
2. **MSAA 关闭**，单点定义在 `src/platform/vita/render_config.h`（4× 会把纹理预算压到 82 MiB < 需求 84 MB）。
3. **纹理档位**：`ui`/真字卡 960、`shell` 512、其余 512、alpha 份额 0.122；常驻字卡用原版字模重排图集（实测 10×1024²，ETC1 5.9 MB）。
4. **主线硬要求：不被拒绝**。拒绝只是安全网，不是设计手段；不验证"拒绝后果"。
5. **不做稀疏提交**：Vita 无按需分页、用户态无缺页回调、AOT 是裸指针访问 ⇒ 稀疏不可实现（见 `vita-resource-budget.md` 第六节后的分析）。
6. **不用通知气泡通道**：`sceNotificationUtilSendNotification` 在真机会在模块偏移 `0xd4` 崩溃（两次 dump 同源）。

## 关键实测数字

| 项 | 值 |
| --- | --- |
| 游戏代码常驻（`.text`+`.rodata`+`.bss`） | 115.4–115.8 MiB |
| 可给 guest 池 | ≈103 MiB |
| 重负载场景资产上界（31 个 arc 全载） | **648.0 MB**（可用 103 MiB 的 6.3 倍） |
| 重负载最重单 arc | `resident.arc` 58.0 MB |
| 显存：渲染+暂存+纹理（最重模型） | ≈100 / 112 MiB |
| 纹理逐张实测覆盖 | 17,818 / 22,289（80%） |

## 下一步（按顺序）

1. **改 `src/aot/hle/os_mem.c` 授予策略**：超额请求从"拒绝"改为授予 `min(请求, 分片额度)`；
   池间留**守卫间隙**（不映射，越界即 fault）；日志同时打印**请求值与授予值**；水位在场景切换时也打印。
2. **重档**：`build/mhgu-gen/switch-1.4-v11`（75 个 `sdk/*.c` 已在）→ `build/vita-aot-game/switch-1.4-v67`，413 对象，
   `gamelib_id` 应仍为 `7a0d2ff5f685605a`（原生源已改，v66 的 manifest 必然不匹配，**不要绕过链接守卫**）。
3. **链接 + 打包**：`gen_game.py link --archive-dir …v67 --out build/vita-aot-game/production-native-v67`，
   VPK `MHGU-Diagnostic46.vpk` / TITLE_ID `MHGU00046`。
4. **流式架构**：loader 线程 + 有界环形暂存 + 按场景清单预取 + CG 播放期间暂停预取（见 `vita-resource-budget.md` 第八节）。
5. **测每帧资产请求率**：IO 轨迹（哪个 arc、何时、多少字节），用于定预取窗口。

## 环境备忘

- 内存探针（可独立装机）：`build/memprobe/probe-v6/mhgu-memprobe.vpk`（TITLE_ID `MHGU00045`，
  画屏 + 写 `ux0:/data/mhxx/`，等 START 退出）。
- 崩溃转储解析：`.psp2dmp` 是 **gzip + ELF CORE**；`gunzip` 后读 `PT_NOTE`：
  `MODULE_INFO`（模块基址）、`THREAD_REG_INFO`（r0 起于 word[4]，cpsr 在 word[20]）、`BUDGET_INFO`（分区预算）。
- 构建工具：`tools/vita/gen_game.py`（`generate`/`archive`/`link`）；`tools/vita` 被 `.gitignore` 排除。
- `render_config.h` 尚未纳入 `RUNTIME_HEADERS`（下次有意重档时一并加，本次加了会与 v66 manifest 冲突）。

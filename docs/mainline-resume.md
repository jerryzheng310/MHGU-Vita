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

1. ~~改 `src/aot/hle/os_mem.c` 授予策略~~ **已做（见下"本轮结果"）**。
2. ~~重档 → v67~~ **已做**。
3. ~~链接 + 打包 → `MHGU00046`~~ **已做**。
4. **流式架构**：loader 线程 + 有界环形暂存 + 按场景清单预取 + CG 播放期间暂停预取（见 `vita-resource-budget.md` 第八节）。
5. **测每帧资产请求率**：IO 轨迹（哪个 arc、何时、多少字节），用于定预取窗口。

## 本轮结果（2026-11-09，步骤 1–3）

- **授予策略**（`src/aot/hle/os_mem.c`）：请求超过可提交额度时**不再拒绝**，改为授予
  `min(请求, 当前可提交额度 >> OS_MEM_SHARE_SHIFT)`（每个池最多拿当前额度的一半：第一个拿 1/2、下一个 1/4……
  所以第一个请求不会占空机器，只要还剩一页就没有池会被饿死）。日志同时打印**请求值与映射值**，
  不同时打 `SHORT GRANT` 并说明"越过映射尾会落进守卫间隙"。每池之后留 `OS_MEM_GUARD = 4 MiB` **不映射**；
  拒绝只剩"连一页都给不出"这一条安全网。`pools_report` 现在逐行打印"映射 N（游戏要 M）"。
  新增 `mhgu_os_mem_pools(const char *why)`（`src/aot/include/os_mem.h`）给场景切换用；**当前无调用者**
  （村庄还没到，场景切换不可观测），头文件里写明这点。
- **归档 v67**：`build/vita-aot-game/switch-1.4-v67`，**413 对象全 rc0**，`libmhgugame.a` 164,810,928 B，
  `GAMELIB_ID 7a0d2ff5f685605a`（**未变**）。
  注意：生成树要用 **`switch-1.4-v10`**，不是 resume 原写的 v11——v11 是对着另一套 `GAMELIB_SRCS` 生成的
  （`ec5aab68eb5e3d01`），归档阶段会拒绝；而 v10 与 v11 的 `main/`、`sdk/` **逐字节相同**，所以内容无差别。
- **链接**：`build/vita-aot-game/production-native-v67/mhgugame-native.elf` link rc 0，160,115,444 B，
  `.text` 111.5 / `.rodata` 1.1 / `.bss` 3.2 MiB；`mhgu_os_mem_pools` 已在符号表，新日志串在 ELF 内。
- **VPK**：`build/vita-vpk/experimental-v46/MHGU-Diagnostic46.vpk`，**75,407,856 B**，
  SHA-256 `b4c82a7eb85ff207fcb3f18bf523fa83ad6137f8f8ba16448ae7c85b4ea81dcd`，TITLE_ID `MHGU00046`，
  条目 `eboot.bin` + `sce_sys/param.sfo`（deflate、flag 0，与 v44 同构，中央目录校验通过）。
  打包流水线：`vita-elf-create` → `vita-make-fself` → 按 v44 的 sfo **等长改字节**（`MHGU00044→46`、
  `Diagnostic 45→46`，偏移 712/764/892）→ python `zipfile` 直接出 VPK（`vita-pack-vpk` 的 data-descriptor
  问题因此绕开）。
- `RUNTIME_HEADERS` 本轮只多了一项：**`src/aot/include/os_mem.h`**（`render_config.h` 早就在里面，
  上一轮"已撤回"的说法是错的：那次替换是空操作，当时链接报"头集不匹配"是因为我把它**重复**加了一遍）。
  v67 是新档，所以记录的是 17 项头文件的当前哈希。

## 环境备忘

- 内存探针（可独立装机）：`build/memprobe/probe-v6/mhgu-memprobe.vpk`（TITLE_ID `MHGU00045`，
  画屏 + 写 `ux0:/data/mhxx/`，等 START 退出）。
- 崩溃转储解析：`.psp2dmp` 是 **gzip + ELF CORE**；`gunzip` 后读 `PT_NOTE`：
  `MODULE_INFO`（模块基址）、`THREAD_REG_INFO`（r0 起于 word[4]，cpsr 在 word[20]）、`BUDGET_INFO`（分区预算）。
- 构建工具：`tools/vita/gen_game.py`（`generate`/`archive`/`link`）；`tools/vita` 被 `.gitignore` 排除
  （里面的文件都已被跟踪，`git add` 需要 `-f`）。
- **轻量测试资源包**（现阶段的装机用包，307 MB = 全包 11.5 GiB 的 2.6%）：
  `build/vita-deploy/mhxx-resources-light-v1/MHGU-resources-1.4.0-light-v1.zip`，
  SHA-256 `70c23f6b2467f656394aa8f6b13b971e037883a3b9719d93614a36fb4c147836`，987 个成员（5 个 exefs +
  981 个 romfs + 清单），ZIP_STORED、flag 0，与全包同构，解到 `ux0/`。清单与选入判据：
  `docs/evidence/resource-light-v1.only.txt`（**不含** `movie/`＝CG、`stage/enemy/player/weapon/village/ev/npc/otomo`
  ＝村庄与战斗、`sound/` 与各语言包＝语音）；缺文件会以真实 open 失败报出来，不会静默。
  打包器新增 `--only <清单>`：前缀匹配，写错行会拒绝打包；**exefs 永不过滤**
  （`resource_check.c` 按精确字节数校验 5 个 blob）。
- `render_config.h` 已在 `RUNTIME_HEADERS` 内（HEAD 就有），`os_mem.h` 是 `a6f3fe4` 一起加进去的。

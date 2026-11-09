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
- **包装错误（2026-11-09）**：`MHGU00047` 装的是 **v67 的 ELF**——重打包脚本由 v46 复制而来，
  里面 `production-native-v67` 的路径没改。日志因此呈现旧行为（堆整块 192 MiB → 剩 491,520 B → 池 0 授予），
  与 `v47 的 eboot.bin` 里 `SHORT GROWTH` 出现 **0 次**、v68 ELF 里出现 1 次互相印证。
  **教训：打包脚本必须带内容闸门**（`strings eboot.bin | grep -c "SHORT GROWTH"` ≥1 才继续），
  已固化在 v48 的打包流程里，且压缩包**再从 zip 里读回 eboot 复验**。
- 正确件：`build/vita-vpk/experimental-v48/MHGU-Diagnostic48.vpk`，**75,407,392 B**，
  SHA-256 `e6ad94a5ad12d9fafbebdb42a1bf6ee4581de0aaa6b03176ee58c4296b9fd23f`，TITLE_ID `MHGU00048`；
  zip 内 eboot 复验：`SHORT GROWTH` 1 次、`grantable to the heap` 1 次；param.sfo 三处已核。
- **VPK**：`build/vita-vpk/experimental-v46/MHGU-Diagnostic46.vpk`，**75,407,856 B**，
  SHA-256 `b4c82a7eb85ff207fcb3f18bf523fa83ad6137f8f8ba16448ae7c85b4ea81dcd`，TITLE_ID `MHGU00046`，
  条目 `eboot.bin` + `sce_sys/param.sfo`（deflate、flag 0，与 v44 同构，中央目录校验通过）。
  打包流水线：`vita-elf-create` → `vita-make-fself` → 按 v44 的 sfo **等长改字节**（`MHGU00044→46`、
  `Diagnostic 45→46`，偏移 712/764/892）→ python `zipfile` 直接出 VPK（`vita-pack-vpk` 的 data-descriptor
  问题因此绕开）。
- `RUNTIME_HEADERS` 本轮只多了一项：**`src/aot/include/os_mem.h`**（`render_config.h` 早就在里面，
  上一轮"已撤回"的说法是错的：那次替换是空操作，当时链接报"头集不匹配"是因为我把它**重复**加了一遍）。
  v67 是新档，所以记录的是 17 项头文件的当前哈希。

## 本轮结果之二（2026-11-09，堆的短授予）

上一轮日志证明：`SetHeapSize 0xC000000`（192 MiB）整块交出后，第一次池请求时只剩 491,520 B、可提交 0。
所以这一轮把同一策略用到堆上（`src/aot/runtime/kernel.c` `heap_grow`）：

- **上限先于"装得下"判断**：先按"可提交额度 − 32 MiB keep-back"取 **3/4** 作为堆的份额（页对齐向下），
  再判 `need > user_rw`（后者只作为真实边界保留，不再是主判断）。
- 超出份额时**短增长**：`new_size = heap_size + share`，日志打 `SHORT GROWTH` 并同时给出"游戏记录的字节数"。
  堆顶之上**不映射**，越界写由桥接报出**它自己的地址**。
- 零份额才拒绝（`grantable to the heap`），与 `os_mem.c` 的一页底线同一角色。
- 严格旗标单 TU 编译 rc 0。

产物：`switch-1.4-v68`（413 对象 rc0，`GAMELIB_ID 7a0d2ff5f685605a`）→
`production-native-v68/mhgugame-native.elf`（link rc 0，160,115,556 B，`.text` 111.5 / `.rodata` 1.1 / `.bss` 3.2 MiB，
`SHORT GROWTH` 串在 ELF 内）→ `build/vita-vpk/experimental-v47/MHGU-Diagnostic47.vpk`
（75,407,856 B，SHA-256 `e887a6e3e90790446a8c2b0aa76119a765a0e053942e2e3d524262db1d26cbed`，TITLE_ID `MHGU00047`）。

**期望的下一步读数**：`[kernel] SetHeapSize SHORT GROWTH: … asked, … committed (heap becomes N bytes,
while the game records 201326592)`；N 应在 **~144 MiB** 量级（237 − 115.8 ≈ 121，其中 3/4 ≈ 91 给堆，
加上已交的 0 起点；实际取决于测量时刻）。随后第一次池请求应拿到非零授予并打 `SHORT GRANT`。

## 内存机制的准确定名（2026-11-09 讨论结论）

"稀疏内存缓存"（首次触摸才提交）**在 Vita 上不存在**：无按需分页、用户态无缺页/异常回调、AOT 裸指针访问
⇒ 未映射访问即进程终止，没有补救机会。能实现"正常游戏"的机制是三件套，且**只能建在文件读取这一层**
（游戏的资产读全部经过 `fs.c`/`romfs.c`）：

| 杠杆 | 作用 |
| --- | --- |
| 额度上限（堆 3/4 份额 + 池份额，每次请求重算） | 机器不死 |
| 守卫间隙（堆顶之上、池尾之后不映射） | 越界变成带地址的 fault，而不是踩坏邻居 |
| **场景驻留**（清单决定哪些 arc 在 `ux0` 上可见；轻量资源包即第一次落地） | 把需求真的降到额度以内 |
| 有界 blob 缓存（`(arc, member)` 键、上限几十 MB、LRU，挂在读盘层） | 减少重复读盘；**不冒充内存** |

正名：**显式驻留集 + 有界 blob 缓存 + 额度上限与守卫间隙**，不是"稀疏内存"。

## 本轮结果之三（2026-11-09，v48 读数 → v49 只动一个常量）

**v48（首个装上新代码的包）读数**：堆 `SHORT GROWTH: 201,326,592 asked, 126,197,760 committed`；
池 #1 要 67,108,864 给 **20,971,520**、池 #2 要 125,829,120 给 **10,485,760**，5 池共 39,845,888；
一个 2 MiB 池水位 `0 of 2048 sampled words non-zero`。随后
`refused (last safety net): 14,680,064 asked, 0 grantable against 35,774,464 free`，
停在 `st32 failed at guest 0x00000000`（guest 函数 `0x009bc00c`，`[fntrace] r0=20031800 [r0+58]=0 [r0+1c]=0`）。
读生成的 C（`build/mhgu-gen/switch-1.4-v10/main/main_126.c:12617`）：那是个容器查找/插入，读 `[this+0x58]`
做黄金比例哈希再存桶——`this` 在我们给的第一块池里且全为 0 ⇒ **一次被拒的分配让容器没初始化完**，
后面就穿过空桶指针。**所以拒绝的代价被完整看见了。**

**唯一的墙是我们自己的额度**：35,774,464 − keep-back 33,554,432 = 2,220,032 可提交，取半 1,110,016，
页对齐向下 = 0 ⇒ 拒绝。机器有钱，是我们的预留把它拒了。

**v49 只改一个变量**：`OS_MEM_KEEP_BACK` 32 MiB → **8 MiB**（它只需覆盖桥接自身分配/栈；
`.text`/`.bss` 已从内核报的空闲值里排除）。**堆的 `KERNEL_HEAP_KEEP_BACK` 故意保持 32 MiB**：
堆还要给"以后再 grow"和之后加载的模块留地方，且日志要的是"池多拿一点"。
`aot_main.c` 版本戳 `diagnostic-v8 → v9`，作为**包内容闸门**（这次打包脚本里断言 + 从 zip 里读回复验）。

产物：`switch-1.4-v69`（413 对象 rc0，gid 不变）→ `production-native-v69`（link rc 0）→
`build/vita-vpk/experimental-v49/MHGU-Diagnostic49.vpk`，**75,407,351 B**，
SHA-256 `47e8709cbaf20c1e36b7a18f0974a2aa70cd96d50127f2ef4bb6c5216c9a9656`，TITLE_ID `MHGU00049`，
zip 内复验：`aot diagnostic-v9` 1 次、TITLE_ID/title 均为 49。资源包不变（轻量包 light-v1）。

**下一轮该看的**：`kept back for the port` 应显示 **8388608**；那次 14,680,064 的请求应变为短授予（约 13 MB）；
再看 `0x009bc00c` 的空存是否消失、下一堵墙是什么（水位是否开始增长是关键）。

## v49 读数（2026-11-09）：预留假设被推翻

`[aot-main] aot diagnostic-v9` 确认装的是新代码。keep-back 行显示 **8388608** ✓。

| 项 | v48 | **v49** |
| --- | --- | --- |
| 池 #1（要 64 MiB） | 映射 20,971,520 | **映射 33,554,432** |
| 池 #2（要 120 MiB） | 映射 10,485,760 | **映射 16,777,216** |
| 已发出 / 槽位 | 39,845,888 / 5 | **65,011,712 / 6** |
| 拒绝次数 | 有（14,680,064 那次） | **只剩 1 次：524,288,000 asked，0 grantable，free 10,608,640**（500 MB 水库，此时确实没钱） |
| 停止 | `st32 failed at guest 0x0` @`0x009bc00c` | **同一处、同一对象** |

**结论：上一轮"拒绝导致容器没初始化"的因果被证伪** —— 预留从 32 MiB 降到 8 MiB 之后，
池拿到的都变多了、那次拒绝消失了，`this = 0x20031800` 的 `[+0x58]` 仍是 0，仍在同一处穿过空指针。
单次改动才看得出这种结果，所以**继续一次只动一个变量**。

静态侧（`main/main_126.c`）：`[obj+0x58]` 由同一类区域的构造/设置函数写：
`f_9bbc0c`、`f_9bbc3c`、`f_9bbce0`、`f_9bbe90`、`f_9bbf40`。故障前日志显示游戏**在读资产**
（`[fs] read #3..#6 (unmapped) +11e7xxxx`）并且 `[set] cmd 5 (language list): 18 of 18 entries written`，
没有任何 romfs open 失败（只有 `subsdk1/2/3` 的探测性 stat 失败，1.4.0 只有 subsdk0，属正常）。

**下一步（一个探针，不再改常量）**：把这 5 个候选初始化地址加进 `[fntrace]` 观察名单，
让下一次运行直接回答"**有没有任何一个曾在 0x20031800 上跑过**"——跑过就是被覆写/清零，没跑过就是路径没走到。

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

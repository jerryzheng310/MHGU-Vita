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

## v50 读数（2026-11-09 15:21，fntrace 探针完成使命）——因果链闭合

新窗口 `0x9bbc00–0x9bc1ec` 命中 15 次：7 个对象（`0x20030010` 起、步长 ~0x4C8，都在池 #1 里）各跑
`f_9bbe90`、`f_9bbce0`（调用者 `0x351f20`），随后一次 `f_9bc00c`（调用者 `0x9bd8b8`）。读生成的 C：

- **`f_9bbe90` = Reset**：先调 `f_9aa878(this)`，然后**清零** `[this+0x58]`（还有 `+0x5c/+0x60/+0x68/+0x6c/+0x480`）。
  这解释了第一个对象 `+58` 从 `20025560 → 0`（`main/main_126.c:12502`）。
- **`f_9bbce0` = SetBuffer**：**无条件**把第二参存进 `[this+0x58]`，若该指针为 0 就**跳过**哈希表初始化
  （`main_126.c:12388`）。每个对象的真实顺序：`Reset → AllocateMemoryBlock(该池) → SetBuffer(obj, 池指针)`。
- **`f_9bc00c` = 查找/插入**：把 `[this+0x58]` 当桶数组基址；为 0 就**返回 0**，调用方接着穿过这个 0 存数
  （`st32 failed at guest 0x00000000`）。

**崩溃对象 `0x20031800`（第 6 个）的池请求就是 524,288,000 B（500 MB 水库）→ 拒绝 → `SetBuffer(obj, NULL)`
→ `+58 = NULL`。** 第 7 个（`0x20031cc0`）是 20 MB 池，同样拒绝；850 MB 水库在循环后拒绝。
`[set] cmd 5 (language list)` 用的正是第 6 个容器。

**水位（本轮最硬的数据）**：池 #1（64 MB 要、32 MB 给）`used at least 262,144`、82/32768 字非零；
**其余五个池全部 0 个非零字**。启动期 65 MB 发出、实际用 256 KB——这些池在启动期是**纯预留**。

### 对我此前结论的更正（审计）

- v48 的"拒绝代价被完整看见"说早了：v48（32 MiB keep-back）在 14 MB 池就被拒、初始化循环中断，
  obj6 根本没走到 SetBuffer；v49（8 MiB）走到 500 MB 被拒、`SetBuffer(obj, NULL)`。两次崩在同一对象。
  真相：**崩溃容器的后备就是 500 MB 硬编码水库，任何 Vita 都给不出**；链条上任何一处拒绝都通向同一个空表。
- v49 的"预留不是原因"也不完整：预留是 v48 的触发点，但不是根因；根因是水库请求本身。

### 已核对的仓库状态

- 本会话 13 个提交（`5a28e94..425ce63`）；**19 个预存 tracked 差异原样未动**（kernel_objects/runtime/tests/code_boot/system_3ds）。
  披露：`os_mem.c`、`aot_memory.c` 的预存未提交差异被 `5a28e94` 一并入库；`gen_game.py` 里原先"本地-only"的
  `render_config.h` 行随 `0a785d5` 入库。v70 manifest 的 29 个原生源哈希与当前文件全匹配。
- `aot.log` 是 `SCE_O_APPEND`：本轮文件里 v9+v10 两行 = 上次运行的残留 + 本次，不是异常。

### 下一步（v51，单变量 + 一个只读探针）

1. **一页下限**（唯一行为改动）：`os_mem.c` 的份额向下取整到 2 MiB 后若为 0、但可提交额度 ≥ 2 MiB，
   就给一页。预期：500 MB 池拿到 2 MiB（水位证明 256 KB 就够启动）→ obj6 的表是真的 → `[set] cmd 5` 过去
   → 下一堵墙（obj7 的 20 MB 或 850 MB 水库）被测量。20 MB/850 MB 当时额度只剩 0.6 MiB，仍会拒——
   崩溃会**移动**，移动本身就是测量。
2. **堆水位**（只读日志，不改行为）：在池报告里顺带采样 `[HEAP_BASE, +kernel_heap_size())`。
   堆拿走 126 MiB 却没有任何用量数据；这个数字决定将来堆/池怎么再平衡。

## v51（2026-11-09，提交 8c78d8f：一页下限 + 堆水位）

**堆的控制语义（本轮问答的结论，先记下来）**：`SetHeapSize` 是请求或失败接口，**没有"实际大小"回执**——
游戏永远记录它要的 192 MB，短授予对它不可见；它的分配器会照常在 `[HEAP_BASE, +192MB)` 发指针，
发到授予之外的指针落在未映射区（堆顶守卫）。所以"控制堆"= 决定信念的哪一段由真内存背书；
"不影响游戏"的条件是**授予 ≥ 真实用量**；不成立时失败也是带地址的 fault（可测，不静默）。
证据：3DS 同引擎用 ≤124 MB 堆跑完整游戏；v50 水位显示池几乎全空。若水位证伪（用量 > ~180 MB 上限），
才是流式架构的触发条件——用户已把这个定为终止判据：**"直到验证堆不能装在这点内存容量为止"**。

更正一条错读：`[fs] read (unmapped) +11e72340` 的 `+11e72340` 是 **romfs 偏移**（`fs.c:144` 的
`path?path:"(unmapped)"` 是"该偏移不在已索引文件里"，仅影响日志命名，不影响行为），**不是** guest 目标地址；
"资产流式目的地是堆"未经证实——落点未知，堆水位正是要回答它。

**代码**（`os_mem.c`，提交 8c78d8f）：
1. **一页下限**：份额向下取整到 2 MiB 后若为 0、但实测空闲 ≥ 2 MiB，就给一页（可为这一页越过 keep-back；
   keep-back 只塑形份额，不再把门）。安全网只剩字面意思：实测空闲不足一页。预期算术（按 v50 实测推演）：
   500 MB 池拿 2 MiB → obj6 的表是真的；20 MB 与 850 MB 请求此时仍各拿一页（free 8.5/6.5 MB ≥ 2 MB）；
   全部 9 个请求非空。
2. **堆水位**（只读日志，不改行为）：`pools_report` 末尾追加一行
   `heap %x is %u bytes (the game records more), used at least %u, %u of %u sampled words non-zero`
   （借桥采样 `[HEAP_BASE, +kernel_heap_size())`，与池同法：1 KiB 一字、双向下界）。需要 `kernel.h`
   （已加入 include；`kernel_heap_size()` 在 `kernel.h:196`，`HEAP_BASE` 在 `rt.h:37`）。
3. 构建戳 v11（`aot_main.c`），打包闸门同时断言 stamp 与堆水位日志串。

严格旗标单 TU 编译 rc 0。产物流水线：v71 归档 → 链接 → `MHGU00051.vpk`（脚本 `/tmp/full51.sh`，
闸门：`aot diagnostic-v11` ≥1、`sampled words non-zero` ≥1、zip 内读回复验、sfo 三处 = 51）。

**下一轮要读的**（按用户终止判据）：
1. 每次池报告末尾的 `heap 8000000 is N bytes ... used at least X, Y of Z non-zero` —— **堆真实用量的第一手数**；
2. 500/20/850 MB 三个请求是否都拿到一页（`SHORT GRANT ... 2097152 mapped`）；
3. `[set] cmd 5` 是否通过、崩溃移到哪（obj7？水库第一次被用？还是跑得更远）；
4. 若出现 `mhgu_aot: st32/st16 failed at guest 0x…` 带非零地址 → 那是守卫间隙在报告某个池/堆的越界点，即"用量超过授予"的实证。

## 评估（2026-11-09）：口径风险——Vita3K 的"空闲"不能外推到真机

Vita3K 游戏内、堆请求时刻实测空闲 **~200 MiB**（116 MiB AOT 代码已映射、游戏在执行）；
真机崩溃转储 `BUDGET_INFO`：game 分区 256 MiB 预算、spare 232.6 MiB，**但读数发生在崩溃时刻，
无法确定是否已把 116 MiB 代码记账**。两种可能：真机给堆+池 **~117 MiB**（记账）或 **~230 MiB**（不记账）。
结论：**Vita3K 只能证明代码路径与用量形状（水位），证明不了真机预算内成立。**
判据：真机跑 v51，第一行 `[os-mem] … bytes of user memory free now` 揭晓口径；
之后按堆水位 X 落格——X≤64 MiB 收敛；64<X≤额度−池 再平衡；X>额度 = 老实交代装不下，
出路只有按场景驻留/流式或压缩 `.text`（111.5 MiB），都是数周级。即使内存收敛，
"正常游戏"仍欠图形主线（NVN→GXM 第一帧）。

## v51 读数（2026-11-09 16:13）：崩溃链消灭，游戏跑到自己的断言

**内存机制全部按设计工作**：
- 9 个池请求**全部非空**，**零拒绝**：64→32MB、120→16MB、2→2、16→6、4→4、14→2、
  **500→2MB@0x25600000（页下限）**、**20→2MB@0x25c00000**、**850→2MB@0x26200000**。
- `[set] cmd 5` **通过**：崩溃对象 20031800 的 `+58 = 0x25600000`（真表）；之后容器操作正常进行
  （`009bbfe4`/`009bc00c` 从新调用者 `0xa6b464/0xa6b114/0x9bc004`，对象 20030010 的表=`0x22400000`）。
- **`st32 failed at guest 0x00000000` 消失**——v46 以来的空指针链彻底关闭。

**堆水位第一手数据**：`heap 8000000: granted 126197760, used at least 65536, 1/123264 non-zero`
——**堆在启动期实际只用 64 KB**（126 MB 授予）。池也几乎全空。**游戏离任何真实内存上限都很远。**

**新停止点：游戏自己的断言**（不是崩溃、不是内存）：
```
[abort] failed check:  in  (:0)   result 0000f001 (2001-0120)
[abort] the game: lr 244a1b0 (_ZN2nn4diag6detail9AbortImpl...), callers:
        24a1efc 249ebb8 249ee48 249d228 | a6b13c | a6b4fc | d868dc
```
- `AbortImpl` = `f_244a1b0`（`sdk/sdk_002.c:19351`）；sdk 断言机在 `f_249d1e8` 一带（调 `f_283d7a8`）。
- 游戏侧帧：`a6b4fc` 在 **`f_a6b3c4`**（`main/main_141.c:2361`，**与 v44 时代崩溃地址 0xa6b40c 同一函数**），
  `a6b13c` 在 `f_a6b0e4`（main_141.c:2173），`d868dc` 在 `main_210.c` 的 `f_d86xxx` 区。
- 文件/行号/消息全空——**我们的 abort HLE 可能没把字符串参数读出来**（待改：经桥解引用 AbortImpl 的
  file/func/msg 指针）。

**下一步（按序）**：
1. 改 `src/aot/hle/abort.c`：把 AbortImpl 的字符串参数（文件/函数/消息/行号）经桥真正读出来并打印——
   那直接说出"哪个检查失败"。
2. 若消息仍空：fntrace 窗口挪到 `f_a6b3c4`（0xa6b3c4..0xa6b524）看断言前的比较。
3. 高概率假设（未证）：游戏对池做了"容量 == 记录值"的检查——短授予与它记录的 500/20/850 MB 不符
   触发断言。若证实，方案是给"会做容量检查的池"足额授予（从水位知道哪些池几乎不用 → 可以从别的池挪），
   或在 SetBuffer 路径上区分"要检查容量的池"与"不检查的池"。
4. 终止判据不变：真机跑一次 v51，读第一行 `[os-mem] … free now`（口径）+ 堆水位行。

## v51 断言解码（2026-11-09，v52 = 修复）：不是内存，是线程核号

**断言来源已完整解码**（v51 的 `[abort] result 0000f001`）：
- `0xF001` = `R_INVALID_ENUM`（`kernel.h:16`），唯一活跃来源是 **`svc 08 CreateThread` 的核号检查**
  （`SetMemoryAttribute` 分支从未触发——日志零命中；整个 trace 里 **只有这一次 svc 08**）。
- 调用参数（trace.log:357）：`CreateThread(prio=0x2c, entry=0x24a1f3c, arg=0x256000b0[500MB池内], stack=0xd484aff0)`。
  **这是游戏的第一个 guest 线程**（水库 worker；t101 等是本移植自己的 boot worker，不走 svc 08）。
- 调用链：`f_d86xxx → f_a6b3c4 → f_a6b0e4 → f_15f013c(分配) → svc 08 → 拒绝 → SDK 断言机 → AbortImpl`。
- 拒绝原因：`native_affinity_mask` 只认 core 0/1/2，游戏要的核（第 4 核或 nn 的"无偏好"负值）落进 default。

**修复（v52，提交 34e2b43）**：`native_affinity_mask` 增加 `case 3 / -1 / -2 → USER_2`
（Switch 第 4 核折叠到 Vita 第 3 用户核，调度器共享；负值不用 USER_ALL——否则 `GetThreadCoreMask`
的逆映射会以 `R_INVALID_ENUM` 失败，制造新断言）。拒绝分支现在**打印被拒核号**。
单 TU 严格旗标 rc 0；stamp v12。

**注意**：thread_new 的 guest 线程路径（entry/arg/stack 桥接）从未被真实执行过——v52 的这次
CreateThread 是它第一次跑。若它有问题，日志会显示（成功日志 `[kernel] CreateThread entry=…`）。

**v52 最终产物**（第一次构建被自己的闸门拦下：重试 edit 时漏了日志行——"gate affinity-log: 0"——
补上后重跑；教训：**多块 edit 被 read-before-edit 拦截后重试，必须逐块核对是否全部带上**）：
`switch-1.4-v73`（413 对象，gid 不变）→ `production-native-v73`（link rc 0）→
`build/vita-vpk/experimental-v52/MHGU-Diagnostic52.vpk`，**75,408,270 B**，
SHA-256 `276f865cf12c426f759ecdacc5d601a3735a1f6cc49604103fc78de1ea82ca11`，TITLE_ID `MHGU00052`；
zip 内复验：stamp v12 ×1、affinity 日志串 ×1。提交链：`34e2b43`（核映射）→ `c796275`（日志行）→
`a1e0e64`（行尾空白，`--check` 这次逐项核对为 0）。

**下一轮读数**：
1. `[kernel] CreateThread entry=24a1f3c arg=256000b0 stack=d484aff0 prio=44 core=? -> handle`——**成功日志**
   （顺带告诉我们游戏真正要的核号）；
2. 线程跑起来后 **500 MB 池的水位应开始增长**（worker 用它的池干活了）；
3. 下一个停止点是什么（thread_new 首跑、或更深的服务调用）。

## v52 读数（2026-11-09 16:54）与 v53 修复（提交 b498f5a）

**v52 成果**：`[kernel] CreateThread entry=24a1f3c arg=256000b0 stack=efec8ff0 prio=44 core=-2 -> 10c`
——**guest 线程第一次真实创建成功**（游戏要的是 `core=-2`"默认核"，我们的折叠生效）。池/堆/容器
全部按 v51 状态正常（9 池非空、[set] cmd 5 过、水位行在）。

**新断言**：`result 0000fa01 (2001-0125)` = `R_INVALID_STATE`，链 `f_d86xxx → f_a6b3c4 → f_a6b0e4 →
f_15effe0 → svc 0x0F`。trace 末行：`svc 0f r0=0000010c r1=00000002 r2=00000004` =
**SetThreadCoreMask(handle=0x10c, core=2, mask=4)**，拒绝日志 `started=0 finished=0 uid_valid=0`。
**根因：游戏用 Switch 的 Create→Set→Start 模式，我们要求线程已启动才能设亲和。**

**v53 修复**（`b498f5a`，`kernel.c` case 0x0F）：
1. **未启动的线程接受亲和设置**：记录 `t->core = r[1]` 即返回 OK——`thread_main` 在入口同一把锁下
   读 `t->core` 并应用，记录即生效；`R_INVALID_STATE` 只留给"启动中无 UID"窗口与已结束线程。
2. 顺带修 UB：负核号现在能过 affinity 检查（第 4 核折叠后），旧代码的 `1ull << (unsigned)-2`
   移位无定义——改为 `want = (core 在 0..63) ? 1ull << core : 0` 后再比对。

**v53 产物**：`switch-1.4-v74`（413 对象，gid 不变）→ `production-native-v74`（link rc 0）→
`build/vita-vpk/experimental-v53/MHGU-Diagnostic53.vpk`，**75,408,074 B**，
SHA-256 `935c9bc5b6728206d9d6d22109aab816df1403fa9c2290ca9db7276e78068c83`，TITLE_ID `MHGU00053`；
zip 内复验：stamp v13 ×1、affinity 日志串 ×1。

**下一轮读数**：`CreateThread` 成功后应见 `svc 09 StartThread` → worker（entry 0x24a1f3c）跑起来 →
**500 MB 池水位应开始增长**（终止判据的关键测量）→ 下一个停止点。

## v53 读数（2026-11-09 17:16）与 v54 修复（提交 28bb797）

**成果**：
- **水库 worker 线程跑起来了**：`t00000050` 在执行（主线程是 t45），`svc 25` → `svc 1c ArbitrateLock`
  → 阻塞在 `0x256000ac`（**500 MB 池内的工作队列**，超时值是 nn 的特殊常量）——worker 等活干，正常。
- 主线程推进到 applet 自控制器：`ISelfController cmd 1/11/12`。
- SetThreadCoreMask 的 `R_INVALID_STATE` 消失（预启动接受生效）。

**新断言（第三次）**：`[fs] OpenDataStorageByDataId is unsupported` → `result 0007d202 (2002-1001)`
= 我们的 `MAKE_RESULT(2, 1001)`，游戏检查该结果即 abort。链：`a650a0 → 255xxxx(sdk fs) →
9bc99c（容器/记录插入区）→ fsp-srv cmd 202`。**根因：fssrv 的按数据 ID 开存储没实现。**

**v54 修复**（`28bb797`，`fs.c` case 202）：回答 `open_romfs_storage()`——设备上唯一的数据树
（1.4.0 更新 RomFS，与 cmd 200 同后端；游戏此时按自己的数据 ID 开的就是这份更新数据）。
**storage_id 与 data_id 记进日志**：若其实是系统档案请求（内容预期不同），下一次运行会以
"读到的字节对不上"的可测失败暴露，而不是藏进成功。单 TU 严格旗标 rc 0，`--check` 0，stamp v14。

**下一轮读数**：`[fs] OpenDataStorageByDataId storage_id=? data_id=?` 的具体 ID；该会话上的
`[fs] read`（读的是什么、多大）；worker 与主线程谁先到下一堵墙。

## 资源转换管线（2026-11-09，用户指令：解包到最细＋降档采样＋ETC1，彻底）

**已落地并证明**：
- `tools/mhxx/etc1enc.c`（`ddbd11d`）：C 编码器。三处真 bug 在互逆测试中抓出并修复——块内像素序
  （列主序，标准 ETC1 编号）、像素高位索引位址（bit i+16，不是 i+15）、**负 delta 符号扩展**
  （`(uint32_t)(-1)<<24` 把基色 OR 成全白——对称测试图恰好全正 delta 才漏网）。修后：圆盘 39.3 dB、
  交叉 40.5、竖直 46.3、随机噪声 13.1（ETC1 诚实地板）。位布局与 `tex.py` 的 3DS 实证解码器
  **逐位互逆**（mirror 测试），全图回验经线性→3DS 块序重排完成。
- `tools/mhxx/etc1_convert.py`（`8db1fcc`）：驱动。arc→member→TEX→**边长=√(level0/bpp)**
  （vram_exact 需要的修法，已验证）→档位（ui/字卡 960、shell 512、其余 512）→编码器→
  `blobs/<sha16>.etc1`(+`.a.etc1`)＋`manifest.jsonl`（**确切字节**＝构建期账本的输入）＋report。
  未解格式报告不猜。编码器由驱动自动编译（freestanding，宿主头残缺的对策）。
- **证明运行**（`build/mhgu-etc1/convert-v1`）：10 张字卡 614,488 B/张（与预测逐字节一致）；
  RGB 白字形零误差；**字卡 alpha 真实 → 双图，常驻成本 12.29 MiB（不是 5.9）**——名字法 0.122
  对字卡失效，数据检测才是对的。4 个未解＝BC 映射开放（0x17/0x13）。

**下一步（资源线）**：
1. **映射进行中**（`tools/mhxx/fmt_map.py`，`/tmp/fmtmap1.log` 存证）：多数决按邻居 MAD。
   已定：**0x13→bc1**（3/3，边距 3.6–6.3 vs 15–32）、**0x17→bc5**（3/3，6.0–16.1 vs 11–30.7）。
   待采：0x19、0x1f（本轮样本未含）。**诚实疑点**：0x17 样本含 UI 名（button_festa），bc5 双通道
   解码 RGB 会丢 B——MAD 量平滑度不量正确性；0x17=_NM=BC5 的普查证据支持 _NM 侧，UI 侧需扩样
   （尤其找 0x17 的非 _NM 成员看 bc3 边距）再锁。
2. 全量批处理：所有 arc → convert（BC 解码在 Python，慢但可行；批后台跑）→ 全量 manifest＝账本。
3. vram_exact.py 的边长修法照转换器实现改，重跑 census（4,461 未解应收编）。
4. 档位决策：常驻字卡 12.29 MiB 超 8 MB 占位——上调配额或字模重排图集。
5. 运行期接线（与 NVN→GXM 主线合流）：纹理经内容哈希查转换存储，设备不解码。

主线的 v54（OpenDataStorageByDataId 回答 romfs）构建完成但**未装机验证**：
`build/vita-vpk/experimental-v54/MHGU-Diagnostic54.vpk`（闸门过，详见 /tmp/full54.log）。

## v15 转向：删 romfs 层，ETC1 原生验证（2026-11-09 深夜，用户指令）

用户决定："不需要PSV处理romfs这一层，把处理romfs层删掉，直接处理etc1，相关资源包放到
data/mhxx，我需要验证的是完整etc1功能"。架构变化：
- **删掉 romfs 兼容层**：fs.c 不再向 guest 服务 romfs（case 200/202 显式拒绝）；romfs.c/h 删除；
  v15 主流程**不再启动 rt_boot_start**（游戏链不在本验证范围）
- **ETC1 原生资源层**：etc1store 装在 ux0:/data/mhxx/etc1store/（manifest+blobs）；
  src/platform/vita/etc1_store.c/.h（父会话手写）：分块扫 manifest（无堆/无逐字节 IO）、
  每行 ok 记账、按名+精确字节核对 blob、取样本
- **aot_main.c v15**：验证流程＝扫描（行数/ok/unresolved/blob_missing/size_mismatch/
  alpha_missing/ledger_bytes 全日志）→ 失配即屏显退 2 → CDRAM 块（256KiB 对齐）全字节加载
  → gxm_menu_show_etc1 上屏（L+R+Start 退出）→ 退 0
- **gxm_menu.h 固定接口**：gxm_menu_show_etc1(data,w,h,mip_count,label)；纹理用
  sceGxmTextureInitSwizzled + SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR；ETC1 需
  SCE_GXM_INITIALIZE_FLAG_EXTENDED_FORMAT（gxm_menu.c 初始化标志须检查/补充并记录）；
  mip_count=1（level0；GXM 侧 ETC1 mip 布局问题留待渲染边界，不虚报）
- **产物**：VPK v55（stamp "aot diagnostic-v15"，门：diagnostic-v15/etc1store/romfs layer deleted
  各 ≥1）＋ MHGU-etc1store-1.4.0-v1.zip（只含 etc1store，解压到 ux0:/data/mhxx/）
- 子代理 a809d6bd 执行：gxm_menu.c 实现、fs.c/romfs 删除、full55.sh、v3 打包器、门与哈希
- **产物（全部闸门过、父会话终验）**：
  - VPK：`build/vita-vpk/experimental-v55/MHGU-Diagnostic55.vpk` 75,406,814 B，sha256
    `1606e90ca9e6b3757739858247dcf75c886e5ec1ea86bdd26a36ea0d8729b9f3`（in-zip 门：
    diagnostic-v15 1、etc1store 4、romfs layer deleted 4、MHGU00055）
  - 资源包：`build/vita-deploy/mhxx-etc1store-v1/MHGU-etc1store-1.4.0-v1.zip` 2,228,895,740 B，
    sha256 `072f210d1b8e625ab79c6b13ed010e17b55191b62491369dfe31a458da24d12c`，33,061 条目，
    zip 内重读账本 2,216,625,608 逐字节吻合；**解压到 ux0:/data/mhxx/ 即装**
  - EXTENDED_FORMAT 结论：原代码只允许 DEFAULT；已改为 DEFAULT|EXTENDED（0x10）透传
    sceGxmInitialize，真机接受与否由 v15 的真实 rc 给出（v55 构建链 v77 archive）
  - romfs.c/h 已删（git rm 随 e05d478 入库）；fs.c case 200/202 显式拒绝并记录；
    gen_game.py NATIVE_SRCS 以 etc1_store.c 替换 romfs.c（v77：413 objects，GAMELIB_ID 不变）
- 上机验证即装：v55 VPK + etc1store 包到 ux0:/data/mhxx/，看屏显与 aot.log
  （期望日志：scan 行总数、blob_missing=0 size_mismatch=0、CDRAM 加载行、
  gxm-menu 的 init flags=0x10 与 texture init rc、显示 SHOWN）

## 全量 corpus 完成＋etc1-v1 资源包（2026-11-09 晚，子代理 3789cedc 执行、父会话复核）

**批处理结果**（4 分片并发，断点续跑，父会话机械复核 3/3 抽查字节精确）：
- 22,289 唯一 tex blob：**22,163 转换成功 + 126 未解**（109 个 stage `_CM` 头变体 `unresolved-texparse`
  ＋17 个稀有格式 id），闸门 a–d 全过（ok 行的 blob 全量核对 0 缺失、0 无引用、0 临时文件残留）
- **账本（实测，非估算）**：颜色 1,549,782,952 B ＋ alpha 666,842,656 B ＝ **2,216,625,608 B**
  （2.06 GiB）；alpha 实际份额 **30.1%**（名字法 0.122 的 2.5 倍，字体卡结论在全库成立）
- 33,059 个 blob 文件（22,163 颜色 + 10,896 alpha 双图），磁盘字节数＝账本数逐字节相等
- 子代理两处写入（均经授权/复核）：etc1_convert.py 的 texparse 拒绝报告补丁（11 行）、
  新增 tools/vita/make_resource_package_v2.py（--etc1-store）

**资源包**：`build/vita-deploy/mhxx-resources-1.4.0-etc1-v1/MHGU-resources-1.4.0-etc1-v1.zip`
= **14,571,498,075 B**，sha256 `799af588e362f9e45addb6deac8d4d8c90041f5bf583cb7ede3e2f01dceb667b`，
68,598 成员（exefs 5 + romfs 35,531 + blobs 33,059 + manifest/report 3），ZIP_STORED，zip 内重读
manifest 重算 total＝report＝磁盘，TITLE_ID MHGU00054 读回验证。

**VPK 注册表补录**：v54 = `MHGU-Diagnostic54.vpk` 75,408,191 B，sha256
`e2ae7555d684c96dcacb405f6dc5d50468f791de3f50f8a7f5ffca45c3041e4f`（此前注册表只记到 v53；
内容闸门 diagnostic-v14/OpenDataStorageByDataId/grantable to the heap 各 ×1 已验）。

**上机验证清单**：装 v54 VPK + etc1-v1 资源包，观察（1）`[fs] OpenDataStorageByDataId storage_id
data_id` 日志行与后续读（虚拟 romfs 层的首次实测）；（2）v53 的 `0007d202` 断言是否越过后出现下一堵墙。

## 决定（2026-11-09）：v54 不测，资源机制以解包为主重构

用户决定：v54（OpenDataStorageByDataId 直接回答 romfs）不符合资源线方向，不装机。
**架构定案（两层）**：
1. **虚拟 romfs 层**：原始 arc/TEX 字节 + 成员级清单索引，按偏移读 → 查清单服务。
   `OpenDataStorageByDataId`/cmd 200/IStorage::Read 全挂这层——**v53 的接口问题被这层吸收**。
2. **转换存储层**：ETC1 blob（etc1_convert 产物）+ manifest；在 **NVN→GXM 边界按内容哈希查表**上传，
   设备不解码。游戏解析器只认原始格式——转换字节永远不直接给游戏读。
关键：游戏在 OpenDataStorageByDataId 之后读什么**未观测**——留给虚拟 romfs 层首个运行
（日志给 data_id + 读对清单的比对结果）。

## UBC 路线（当前正在收口）

纹理格式可行性验证独立于主线：探针自包含（内嵌 65,536 B 原版 BC3），只问
"GXM 收不收 BC3 字节当 UBC3"。真机已到第一帧 Draw；**全部墙账、错误码实测字典、
构建/装机流程、日志判读、判决分支见 [UBC 路线真机验证](ubc-route-verification.md)**。
压缩纹理判决只能由实体机给出（Vita3K 在该调用上直接死进程，无 rc）。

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

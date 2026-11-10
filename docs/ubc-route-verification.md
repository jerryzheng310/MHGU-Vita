# UBC 路线真机验证 · 对接文档

**范围**：只回答一个问题 —— **PS Vita 的 GXM 收不收 Switch 原版 BC3（DXT5）字节直接当 `UBC3` 用？**
本文件是这条验证线的**全部事实、代码接缝、构建流程、日志判读与判决分支**。看完这一份就能接着干，不需要翻历史会话。

- 状态的唯一权威是**真机日志**（`ux0:/data/mhxx/aot.log`）。Vita3K 只能测到 CPU 侧逻辑，**压缩纹理初始化会让模拟器进程直接死**（无返回码），所以纹理判决只能由实体机给出。
- 主线硬要求仍然是**不被拒绝**：每一次 guest 分配都要对着实测容量成立。UBC 探针是**格式可行性**判定，不涉及分配策略。

---

## 1. 当前状态（一行）

探针管线已经打通到**第一帧 Draw**：GXM 初始化、上下文、着色器、纹理对象、render target、`BeginScene`、uniform 全部在真机通过，**`sceGxmTextureInitSwizzled(UBC3_1BGR)` 返回 0（原版 BC3 字节被接受）**；最后一道墙是 `sceGxmDraw` 返回未公开码 `0x805b001f`，v34 把纹理数据从 `.rodata` 搬进 **CDRAM** 后再测——**该轮结果未回**。

判决口径：屏上出现可辨识的 em071 敌怪贴图 ⇒ **UBC 路线成立**，纹理转换线改走 UBC；若换 CDRAM 后仍是 rc ⇒ 压缩 BC 路线在用户态被挡，进入 PVRTC 决策点（见 §8）。

---

## 2. 探针设计（为什么是"一个内嵌资产，别的都不要"）

| 项 | 做法 | 原因 |
| --- | --- | --- |
| 资产 | `src/platform/vita/ubc_probe_data.h`，65,536 B，原版 Switch BC3 level-0 字节（`enemy\em071\em071_00\mod\em071_02_BM`，256×256） | 完全不依赖资源包/转换产物，验证与 store 状态解耦 |
| 依赖 | 无 store、无 ETC1 机制、无 romfs、无 shader 预编译产物（GXP 在启动时由 patcher 建立） | 单变量：唯一的变量就是"GXM 收不收 BC3" |
| 入口 | `aot_main.c` 的 `main` 只调 `gxm_menu_show_ubc(ubc_probe_data, 256, 256, "UBC3 PASS-THROUGH PROBE EM071")` | 没有菜单/游戏逻辑参与 |
| 显示 | 960×544 render target + 一张 512×128 的 quad 画在 (224,208) + 一行标签 | 屏上能判读，且失败屏保留 |
| 失败路径 | `res_screen` 画 960×544 + 512×128 失败信息（CDRAM） | 硬件没有控制台，屏幕是唯一反馈通道 |
| 日志 | `mhgu_aot_log_line` 把 `gm_log`/`rs_log` 落到 `ux0:/data/mhxx/aot.log` | 同上 |

退出：L+R+Start。

---

## 3. 真机墙账（v26 → v34，全部为实测，不是推测）

每一轮**只改一个变量**。这张表是本项目最贵的知识，不要重走。

| 轮 | 日志证据（原文片段） | rc | 根因 | 修复 | 依据 |
| --- | --- | --- | --- | --- | --- |
| v26/v28 | `ngx_start failed … step=2` | `0x805b0017` DRIVER | `parameterBufferSize` 太小 | 0x40000 → **1 MiB** | 文档最小 0x40000 能过 API 校验但驱动拒绝；vita2d／官方样例用 1 MiB/16 MiB |
| v29 | `create vertex program failed` | `0x805b0003` INVALID_VALUE | 顶点属性 `regIndex` 硬编码（猜 1） | 用 `sceGxmProgramFindParameterByName` + `GetResourceIndex` **查程序自己的参数表**→ 实测 `in_pos=0 in_uv=4` | 真驱动校验语义→寄存器分配，Vita3K 不校验 |
| v30 | `etc1 texture init failed`（UBC 模式下的误标签） | `0x805b0005` INVALID_ALIGNMENT | 内嵌数组在 `.rodata`，地址尾数 `0x…14` | `__attribute__((aligned(0x1000)))`；并把日志标签改成按 `s_ubc_mode` 命名 | 4 KiB 页对齐覆盖该平台所有纹理对齐规则 |
| v31 | `reserve vertex uniform buffer failed` | `0x805b0006` NOT_WITHIN_SCENE | 默认 uniform 缓冲在 `BeginScene` **之前**预留 | 查找留场外、**预留＋上传挪进 scene 内、每帧一次** | API 契约：reserve/upload 属于 scene 内状态 |
| v32(v33 修) | `begin scene failed`（每帧） | `0x805b0003` INVALID_VALUE | ① 色彩表面按**只读**映射（它是 GPU 的渲染**目标**）② RT 驱动块自管但从未 GPU 映射 ③ `validRegion` 传自建结构 | ① 改 `READ\|WRITE` ② `driverMemBlock = -1` 交 SDK ③ `validRegion = NULL` | 对齐 vita2d 真机形态（其色彩表面读写映射、驱动内存 SDK 自分配） |
| v33 | 首帧 `draw … failed` + 之后 600 条 `begin scene failed rc=0x805b0007` | `0x805b001f`（Draw）/ `0x805b0007` WITHIN_SCENE（后续） | ① Draw 拒绝指向 `.rodata`（US 虚拟地址）的纹理数据 ② **Draw 失败路径直接 return，scene 没关** ⇒ 后续每帧 BeginScene 全炸 | ① BC3 字节 memcpy 进 **CDRAM** 块（256 KiB 粒度）再 init 纹理 ② 新增 `gxmm_scene_abort()`：任何 scene 内失败先 `EndScene` 再返回 | 本机唯一真机验证过的采样路径（`res_screen` 失败屏）与 vita2d 全部纹理都住 CDRAM |
| v34 | 待回 | — | — | — | — |

### 3.1 错误码实测字典

| 码 | 名字 | 本线遇到过的场景 |
| --- | --- | --- |
| `0x805b0003` | INVALID_VALUE | 顶点程序寄存器；BeginScene（只读色彩表面 / 自管 RT 驱动块）；EXTENDED_FORMAT 在用户态被拒（`sceGxmInitialize` 返回同码） |
| `0x805b0004` | INVALID_POINTER | Vita3K：`sceGxmDraw` 传 NULL indexData |
| `0x805b0005` | INVALID_ALIGNMENT | 纹理数据指针未对齐 |
| `0x805b0006` | NOT_WITHIN_SCENE | uniform 缓冲在 scene 外预留 |
| `0x805b0007` | WITHIN_SCENE | **scene 泄漏**（上一帧没 EndScene）——看到它先查泄漏，不要查参数 |
| `0x805b0017` | DRIVER | GXM 初始化参数缓冲过小 |
| `0x805b001f` | **未公开** | `sceGxmDraw`：纹理数据指针指向 `.rodata`（`SCE_GXM_ERROR_INVALID_TEXTURE_DATA_POINTER` 是 `0x805b0019`，**别混用**） |

> `0x805b001f` 在 VitaSDK 头与 Vita3K 枚举里都**没有**（两家的号段还互相矛盾）。它的语义只能由实测反推，所以 v34 的修复是**证据驱动**（对齐真机验证过的内存布局），不是文档驱动。写文档时不要给它编造名字。

---

## 4. 代码地图（改哪里）

| 文件 | 关键内容 |
| --- | --- |
| `src/platform/vita/ubc_probe_data.h` | 内嵌 BC3 字节，`aligned(0x1000)`，`UBC_PROBE_W/H = 256` |
| `src/platform/vita/aot_main.c` | 版本戳 `aot diagnostic-vNN`（内容闸门）；`main` 只调 `gxm_menu_show_ubc(...)`；失败走 `verify_failed()` → `res_screen` |
| `src/platform/vita/gxm_menu.c` | 显示管线全部接缝（见下） |
| `src/platform/vita/native_gxm.c` | 初始化：默认与 `DEFAULT\|EXTENDED_FORMAT` 透传；拒绝后把 provider 复位成 UNSTARTED（允许重试） |
| `src/platform/vita/res_screen.c` | 失败屏；CDRAM（256 KiB 粒度）→ 回退 `USER_RW_UNCACHE`；实测过 `SetFrameBuf 0x80024003` 是 CDRAM 不足 |
| `src/platform/vita/render_config.h` | `MHGU_RENDER_MSAA = NONE`（4× 会把纹理预算压到 82 MiB < 需求 84 MB） |
| `src/platform/vita/etc1_store.c/.h` | 资源 store 扫描器（本线**不参与**，UBC 探针自包含；改纹理线时才用） |

`gxm_menu.c` 的关键接缝与常量：

- 块表 `s_blks[GXM_BLK_COUNT]`（8 块，全部 4 KiB 页对齐分配）+ `s_ubc_blk`（v34 的 CDRAM 暂存）。
- `gxmm_blk_map(b, label, attrib)`：**必须以 `READ|WRITE` 映射色彩表面**，其余只读。
- `s_mvp_param` / `s_tint_param` / `s_mvp_comp` / `s_tint_comp`：**一次查表、每帧只上传**。
- `gxmm_scene_abort(rc)`：scene 内任何失败 → `EndScene` → 返回原 rc（防泄漏）。
- `gxmm_render_frame()`：`memset` 清底 → `BeginScene(ctx, 0, rt, NULL, NULL, NULL, &color, &depth)` → 设程序 → **reserve/upload uniform** → 设 viewport/stream/纹理 → `sceGxmDraw` × N → `EndScene` → `sceGxmFinish` → `sceDisplaySetFrameBuf`。
- `s_ubc_mode`：`true` = UBC3_1BGR；`false` = ETC1_1BGR（ETC1 路径在 DEFAULT 上下文下**主动跳过**——实测该调用是**崩进程**而不是返回 rc）。

---

## 5. 构建 · 打包 · 装机

```bash
# 1) 生成归档 + 链接 ELF
/usr/bin/python3 tools/vita/gen_game.py archive \
    --generated build/mhgu-gen/switch-1.4-v10 \
    --out build/vita-aot-game/switch-1.4-vNN --jobs 4
/usr/bin/python3 tools/vita/gen_game.py link \
    --archive-dir build/vita-aot-game/switch-1.4-vNN \
    --out build/vita-aot-game/production-native-vNN

# 2) SELF
V=/usr/local/vitasdk/bin
$V/vita-elf-create  build/vita-aot-game/production-native-vNN/mhgugame-native.elf $D/eboot.velf
$V/vita-make-fself  $D/eboot.velf $D/eboot.bin

# 3) 内容闸门（必须）
strings -a $D/eboot.bin | grep -c "aot diagnostic-vNN"          # ≥1
strings -a $D/eboot.bin | grep -c "UBC3 PASS-THROUGH PROBE EM071"  # ≥1

# 4) param.sfo（从 experimental-v44 模板按偏移打补丁：712/764/892）
# 5) ZIP_DEFLATED 打 VPK（eboot.bin + sce_sys/param.sfo）
# 6) 闸门复查：解压后再 strings 一次（in-zip 校验），并打印 sha256 + 字节数
```

规则（踩过两次亏）：

- **改动版本戳时，构建脚本里的闸门字符串必须同步 sed 更新**，否则闸门永远失败（假失败）。
- **每一次字符串替换都要 assert + 写后 grep 验证**——跨行的 `%llu` 和过期锚点都曾静默 no-op。
- **闸门要"进 zip 后再验一次"**，不能只验中间产物。
- 装机与覆盖：`sce_sys/param.sfo` 的 TITLE（偏移 892）决定覆盖安装。当前调试期**保持同一 ID `MHGU00071`**，目录名可随轮次变（`build/vita-vpk/experimental-vNN/`），**ID 不变**才能直接覆盖，不用卸载。
- 装完跑，把 `ux0:/data/mhxx/aot.log` 贴回来。

---

## 6. 日志判读速查

按出现顺序，每行含义：

```text
[aot-main] aot diagnostic-vNN …            ← 版本戳。和 VPK 不一致 = 装错了
[gxm-menu] ubc init flags=0x0 …            ← DEFAULT 上下文（UBC 不需要 EXTENDED 门）
[gxm-menu] vertex regs queried: in_pos=? in_uv=?   ← 寄存器查询结果（实测 0 / 4）
[gxm-menu] render target 960x544 msaa=0    ← RT 建好（出现在纹理日志之后 = 纹理 init 已过）
[gxm-menu] ubc staged to cdram base=…      ← v34：BC3 已进 CDRAM
[gxm-menu] ubc texture data=… format=UBC3_1BGR swizzled
[gxm-menu] draw ubc quad failed rc=…       ← Draw 墙
[aot-main] ubc route verified: …           ← 通过
```

判读要点：

- **`texture init failed` 不出现** = BC3 格式被收下（这条比任何推断都硬）。
- 出现 `begin scene failed rc=0x805b0007` **成片刷屏** → 是上一帧 scene 泄漏（v34 已修），不是新问题。
- `data=` 地址：`0x9…`/CDRAM 段 vs `0x8…`（`.rodata`）——v33 的墙就是后者。
- 失败时会紧跟 `res-screen … fb uid=… kept`：说明失败屏留住了，画面不会黑。

---

## 7. 已证 / 未证（不要越权表述）

### 已证（真机）

- 1 MiB 参数缓冲下 `sceGxmInitialize` + DEFAULT 上下文成立。
- 顶点/片段程序可用，属性寄存器必须查表（`in_pos=0`、`in_uv=4`）。
- **`sceGxmTextureInitSwizzled(… UBC3_1BGR …)` 返回 0**：原版 BC3 字节被接受为 UBC3 纹理对象。
- `BeginScene` 在"色彩表面读写映射 + SDK 驱动内存 + `validRegion=NULL`"下成立。
- 失败屏（CDRAM）在真机可用。

### 未证

- 第一帧 Draw 通过（v34 待回）。
- 画面正确（贴图朝向/颜色/采样器状态）。
- ETC1 路线：仍被"`EXTENDED_FORMAT` 需要 Vsh 侧初始化、用户态被拒"卡住（用户态强开会拖进 `SceGxmInternalForVsh` 导入，风险是整包起不来，故只在日志里如实记拒绝）。**UBC1/2/3 的 SDK 头没有 Vsh 注解**，这是本线成立的前提。

---

## 8. 判决分支

### A. v34 出画（可辨识 em071 贴图）

纹理线切 UBC，资源侧工作全部已就绪，且**格式无关**（档位/台账/清单不变）：

1. **直通**：`≤ 档位` 的 BC1/BC3 成员（BC1 4,263 + BC3 10,577 = **14,840 / 22,289**）原字节直通，零重编码 → 0 损失、0 时间。
2. **超档重编**：DXT 编码器复用现有 downsample + 回环验证方法论（`tools/mhxx/etc1_convert.py` 的管线可换编码器）。
3. **bc4/bc5 法线**（6,175 + 909 ≈ 7k）：UBC4/UBC5 有对应格式（`UBC4_*`、`UBC5_*`），可直通或转 BC3/RGBA8。
4. 台账换成 UBC 口径（现有 `2,216,625,608 B` 是 ETC1+alpha 口径；UBC 直通后体积基本等于原 BC 体积，需重新出账）。
5. 包：`etc1store-v2` 的**分片目录结构可复用**（blobs 两字符分片解决 FAT 元数据）；只换 blob 内容与清单里的格式列。

### B. 仍是 rc（换 CDRAM 也不行）

- 压缩 BC 在用户态被挡 → 剩 PVRTC（自家编码器，周级工作量）；**这是用户决策点**，不要自行开工。
- 另一条低成本路：**RGBA8/565 直采**（体积 4–8×，需要重新算 112 MiB 显存预算 → 会推翻档位方案，同样是用户决策点）。

---

## 9. 风险与坑（本线专属）

1. **Vita3K 不能当纹理裁判**：压缩纹理 init 直接死进程（无 rc）。别用它"复现"再下结论。
2. **`.rodata` 指针不可用于采样**（v33 实测）。任何 guest 侧采样数据都要先落到 CDRAM/USER 映射块。
3. **场景泄漏会伪装成参数错**：`0x805b0007` 成片 = 上一帧没关 scene。
4. **未公开码不要编名**：`0x805b001f` 只写码，不写名字。
5. **失败日志标签曾被误植**（UBC 模式打印 "etc1"），会误导排查——现按 `s_ubc_mode` 命名，改动时保持。
6. **同 ID 覆盖**：调试期不要改 TITLE_ID，否则要卸载重装，浪费一轮。

---

## 10. 复现清单（新接手者照做）

1. `git log --oneline -12` 看轮次（v26→v34）。
2. 读 `src/platform/vita/gxm_menu.c` 的 `gxmm_render_frame` 与 `gxmm_show_common` §7/§8。
3. 用 §5 的命令重建；闸门三条必须过。
4. 装机、跑、取 `ux0:/data/mhxx/aot.log`。
5. 对着 §3 与 §6 判读；一次只改一个变量；改完更新版本戳与构建脚本闸门字符串。

---

## 附：与本线并行的其他状态（避免误判归属）

| 项 | 状态 |
| --- | --- |
| romfs 兼容层 | **已按用户指示删除**（`src/aot/runtime/romfs.c` 移除，`fs.c` case 200/202/203 显式拒绝并记日志） |
| 资源 store | `ux0:/data/mhxx/etc1store/`（分片 v2，33,061 条目，2.23 GB）；本线探针**不依赖**它 |
| ETC1 转换产物 | 22,163/22,289 成功、126 未解；台账 2,216,625,608 B；alpha 实测占 30.1% |
| 游戏启动主线 | OpenDataStorageByDataId 之后读什么**未观测**（原 romfs 层已删，需重新观测 fs 墙） |
| 图形主线 | NVN→GXM 尚未开始；本线打通的是"GXM 能不能吃压缩贴图"这一前置事实 |

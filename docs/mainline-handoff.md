# MHGU-Vita 主线交接 · v320

更新于 2026-12-16。先读本页，再按需打开[资产提取](game-assets.md)、[开发环境与构建](build-vita.md)和[后续任务](plan.md)。下文版本号分别属于程序和两层数据，不能按最大版本号只装一个包。

**接手位置**　Linux Vita3K 已看到开场 CG、原版菜单、选档和有 3D 预览的建角页，能切换脸型、彩绘和语音选项。尚未证明可以正常进村游玩。v320 没有实体 PSV、Windows 或完整音频验收。旧文档的 v64、v243、v257 是各自时间点的记录。

## 本机保留的验证基线

程序在 `build/native-title-v243/vpk-v80/`，该目录名是历史编号。以其中的 pair-manifest.json 和下表为准。制作该包时 HEAD 为 `64b49addae46761b06823876144e654dc89c4699`，含当时工作区修改，单独检出这个旧提交不能得到 v320。程序 ID 为 MHGU00071，APP_VER 为 01.77，ATTRIBUTE2、EBOOT_APP_MEMSIZE、EBOOT_PHY_MEMSIZE 都是 0。

| 顺序 | 本地文件 | SHA-256 |
| --- | --- | --- |
| 1 | vpk-v80/MHGU-Vita-AOT-v320.vpk | `e02fef60a8a0808f8bae3880626014de2b9842f9c9a87e094c228ddaf8e9b48e` |
| 2 | vpk-v80/MHGU-Vita-BootResources-v297.zip | `595320d9afb2ad8b73b3af22a77613d9456bc0b737655baddcb74b0373f5e2ad` |
| 3 | evidence/mem-v319-models-v1/MHGU-Vita-Creation-v319.zip | `bd3162fdd28a1e2c4ab733ec2eadad154ff56c33404d988b41b1906ac16ca01c` |

三个相对路径都从 `build/native-title-v243/` 起算。Git 仓库不带这些文件。现有包可用 sha256sum 复核。新构建的 ZIP 封装和清单摘要可能与上表不同，另核对成员和部署后的目录。

## 从干净目录复现已验证程序

按[构建说明](build-vita.md)先完成常规生产链接。若要对照**这次实际运行过的 v320**，在同一 shell 额外执行下面两步。仅依赖新构建目录，无需旧包或旧对象。

```sh
record_step historic-link sh tools/vita/relink_v320.sh "$R" "$R/historical"
record_step historic-package "$PY" -B tools/vita/pack_title_vpk.py \
    "$R/historical/mhgugame-native.elf" "$R/historic-package"
cat "$R/historic-package/sha256.json"
```

取 historic-package 下的 VPK。常规构建与原增量构建的 436 个归档成员及入口对象逐一相同，但 lz4.o 和 SceCommonDialog 的链接位置不同。历史脚本将归档副本中的 lz4.o 放到末尾，并按当时顺序链接 SDK 库，强制检查 ELF 摘要。该脚本仅用于这次版本复现。开发新版本继续使用常规构建。

- 实测历史顺序的 ELF 为 `d1717d8d321bf36e5aeb844f12f7eabc6ca4f64d9e234f8834ff17f24a9eade0`，eboot.bin 为 `64f5d9e83d14016bba66a4ea2528ca1a2256ad540a805bf02338b2ff8a28f2c8`。重建包三个文件的 SHA-256 全部与验证包一致。VPK 内时间戳变化，整包哈希不同。
- 常规链接的 ELF 为 `1004a9b2773bf7f04e72a0d6d13095041c9741c44853417cd18a9b3cfc905b50`。两条路径均完成打包回读。交接时未另外启动重建包。回执保存在本机 `build/handoff-v320/evidence/`，其中 full-arcs、compare-assets、manifest-diff、compare-archive、historic-link 和 vpk-diff 各有独立的 -v1 目录。

## 安装和复测

1. 先退出程序，复制整个 `ux0:/data/mhxx/save/` 作为备份，保留原来的 sdcard 和日志。现有样本 save/save_0/system 与 system_backup 各 5,159,100 字节。不要用空目录覆盖存档。
2. 在 Vita3K 安装程序 VPK。两个 ZIP 作为数据解压，先 v297，再用 v319 同路径覆盖，保留基础层其余文件。目标是 **`ux0:/data/mhxx/data/native/cpu/catalog.mrsc`**。若压缩包已有上层目录，按此终点对齐。Windows 在 Vita3K 实际配置的存储根下找 ux0。避免多套 data 或额外套一层包名。
3. 核对 catalog.mrsc 和 player.mrsc 的覆盖后摘要，见[资源说明](game-assets.md)。使用普通内存配置。首轮用 Linux Vita3K v0.2.1-4628-53653f62c、Vulkan 对照，先看警告页、CG、跳过和主菜单，随后分别检查新建和继续游戏。
4. 首次无档时记录提示和确认键响应。已有档先核对选档名和外观。独立测试档中切换性别、脸型、发型、眼色、彩绘和语音，观察特写、返回、确认与重新载入。测试写档时避免覆盖已有角色。进村必须同时看到场景、NPC 和可操作角色，单有 HUD 或角色不算。
5. 退出前后保存本轮 `ux0:/data/mhxx/aot.log`、`trace.log` 和模拟器日志末尾。下次启动会重建项目日志。正常低日志模式下 trace.log 可以为空。报告需包括三件套版本、模拟器构建号、后端、存档来源、最后可操作页面和第一个错误。先看最早的读写失败、资源拒绝或内存分配失败，避免将后续异常回溯误当首因。

## 操作和已知局限

| 操作 | 建角检查方法 |
| --- | --- |
| 确认、取消、预览 | 圆圈、叉、方块。按 Vita 逻辑键核对模拟器映射 |
| 翻页与组合键 | L/R 翻页，按住 Select 配合 L/R 发送 ZL/ZR，单独按下再松开 Select 发送 Minus |
| 名字输入 | 原键盘可用时优先用原键盘。备用输入用右键添加、上下切换、左键或方块删除、三角切大小写、L/R 跨五项、圆圈确认、叉取消。检查空名提交和取消路径 |

- v312 至 v315 留有建角保存样本。v320 载入 Afa、Bab 并检查外观，见本地截图。记录含脸型 Type 18、彩绘 11、语音 Type 20。语音资源加载不等于已听到正确声音。还需逐项核对选档文字、颜色、头发透明边缘、脸部叠层以及不同组合的保存结果。
- v317 进村尝试出现黑底、人物与 HUD，约 2.3 FPS。重点查 `arc/village/v01/{v01,a00}`、`npc/v01`、`ev/v002`、`npc/pet/011_s00`、`loc/arc/npc/talk`。本输入未找到 `eng/arc/npc/talk_eng`。m/060 的 helm、wst 请求也需与源树区分。先核实语言回退和可选资源，不能靠伪造空文件消错。v320 尚无完整村庄复测。
- 实体 PSV 有用户确认的独立 movie05 v16 与 Scene64 诊断场景。它们只证明各自的播放与绘制路径。Windows 旧记录涉及 4195 警告页冻结、4628 下 v302 的内存分配失败，均不能替代新包测试。

## 性能与定位入口

以下为历史 Linux Vita3K 4628、Vulkan、UHD 630 样本。测试使用隔离的 HOME 和虚拟显示环境，音频输出为 dummy。模拟器表现不能外推为 PSV 实机帧率。

| 项目 | 观察 | 下一步 |
| --- | --- | --- |
| 首屏 | 首批 128 帧反推起始时间约 60.8 秒，v319 约 63.1 秒 | 分开计量加载、I/O、逻辑和首帧提交。该估计不是逐帧录像时间 |
| 启动 I/O | trace 打开次数 665 → 1，.cpu 打开次数 887 → 731。语音 20 样本 32 → 17 | 看 native_cpu_store.c 与 native_resources.c 的窗口复用、首次摘要校验和重复打开 |
| 帧率 | 菜单样本约 18–24 FPS。建角稳定片段每 128 帧约 9.9–10.4 秒，约 12–13 FPS，切换时更低 | 分离 AOT 更新、动画、资源查找、命令提取和 GXM 等待 |
| 建角负载 | 抽样 21 次绘制、4,153 三角形、467,968 字节，贴图最高 128×128。提交加完成约 2–3 ms，显示等待约 8–10 ms | CPU 侧仍有大量未归因时间。现有数据不足以认定模型面数或贴图是主因，先保留画质 |

- 游戏逻辑与系统适配从 `src/aot/runtime/`、`src/aot/hle/` 查起。文件入口跟踪 fs.c、native_resources.c 和平台 native_cpu_store.c。端上从转换后文件读取，原始镜像仅在开发机处理。
- 图形入口为 nvn.c 的场景提取、title_gui_capture.c 和 title_gui_present.c，Vita 的 title_frame.c、title_player.inc 和自写 shader 执行原生 GXM 绘制。建角格式见[模型和材质](formats/title-player-creation.md)。菜单见[选中条](formats/title-gui-menu-strips.md)。
- 旧 3DS 路线、旧 RomFS 实现和暂停的 native_arbiter 等源码随交接保存，不能据此判断它们已进入生产包。以 gen_game.py 的生产源清单与链接报告为准。
- 本机历史依据位于 `build/native-title-v243/evidence/` 的 v320-boot-io-v1、v320-timing-v1、v320-verify-v1、v320-final-review-v1 和 v320-vita3k-v1。截图在 `v320-{cg,menu,male,Bab,face,paint,voice20}-v1/screen.png`。完整旧交接可用 `git show 64b49add:docs/mainline-handoff.md` 读取。旧输出路径仅用于追查历史，不作为新构建依赖。

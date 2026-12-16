# 从 Switch 1.4.0 输入到完整资产树和 Vita 数据包

本页覆盖本项目使用的 MHGU 本体 1.0.0 与更新 1.4.0（v262144）。从仓库根目录执行。只用自己持有的备份和本地授权输入。不要把私有输入、提取结果、密钥、票据、截图和日志提交到 Git。先读[开发环境和构建](build-vita.md)的环境段。

## 选择起点

| 手头已有 | 从哪一步继续 | 预期输出 |
| --- | --- | --- |
| 只有本体和更新的本地备份 | 第 1 节 | 合并的 ExeFS、RomFS 和索引 |
| 已有 updated/exefs、updated/romfs、modules.json | 第 2 节校验 | 确认版本和目录层级 |
| 需要每一个 ARC 的原始成员 | 第 3 节 | 按归档分目录的成员和完整键清单 |
| 只需要运行现有移植 | 第 4 节或直接安装配套包 | v297 基础包和 v319 覆盖包 |

**完整提取范围**包含合并 RomFS 的全部松散文件和其中每个 ARC 的第一层成员。原始 MOD、TEX、LMT、MRL、SPK 等解压后仍为游戏格式。全量导出不会自动生成可渲染村庄，也不会把所有素材转成 GXM 资源。PSV 只读取选定的离线转换结果。

## 1. 恢复外层输入

工作区已有只读 `references/repacks/switch_pack/`。正常构建跳过本节，绝不能在该目录重跑解包。以下记录这份输入的来历与在独立空目录复建的方法。原始输入没有随 Git 发布，裸仓库还需准备下面的本地依赖。

- 私有 `references/MHGU/` 保存原本体和更新文件。用 `unpack_pfs0.py` 的 `jobs` 对照两个预期文件名，版本和内容优先于文件名。
- 私有 `references/repacks/switch_pack/` 内的 `unpack_pfs0.py`、`prepare_keys.py`、`run_decrypt.py`、`extract_romfs.py` 属于用户的提取环境，路径相对脚本位置解析。它们不在本仓库版本控制中。没有此环境时可直接提供已合法导出的同版本合并目录和模块清单。
- 本机 `references/tools/hactool/` 的 Git 基点为 `1d64a83450e025622f3468c28fc4164dad2c5ef6`。私有工具支持从本地文件接收授权输入。原始私有目录 `references/switch_keys/` 仅供本机工具使用。不要在命令行或交接报告中输出密钥值。
- 建议为重建预留至少 65 GiB 空间和 35 万可用 inode，另计已有输入和编译缓存。仅合并镜像与文件树就各约 11.47 GiB。若只做运行包，无需另存全量 ARC 成员。

下面用独立工作目录保留脚本要求的两级相对路径。既有 `references` 仅作为输入。把 `work` 换成**尚不存在**的本地私有路径。若需保留隔离工作目录，确保其不在 Git 工作树内。每个正式步骤写新的 evidence 目录，失败后保留现场。

```sh
set -eu
umask 077
root="$PWD"
work="$HOME/mhgu-private-export-01"
mkdir "$work"
ln -s "$root/references" "$work/references"
raw="$work/repacks/switch_pack"
mkdir -p "$raw/logs" "$work/evidence"
for name in unpack_pfs0 prepare_keys run_decrypt extract_romfs; do
    cp "$root/references/repacks/switch_pack/$name.py" "$raw/"
done
for step in unpack_pfs0 run_decrypt extract_romfs; do
    /usr/bin/python3 -B tools/mhxx/evidence_run.py --out "$work/evidence/$step" -- \
        /usr/bin/python3 -B "$raw/$step.py"
done
```

逐步核对以下检查点。计数来自当前私有输入的历史提取报告。交接时没有再次处理原始安装包。

1. `extraction-manifest.json` 记录 PFS0 逐项复制和 SHA-256 回读，本体、补丁各 7 项，分到 `base-nca` 与 `update-nca`。原报告对 6 个实际内容 NCA 做过 CNMT 核对。补丁未附带 4 个 DeltaFragment，不能记成全部 CNMT 项已获得。
2. 用本体 Program NCA 作为 BKTR 的真实基底，更新 Program NCA 作为差分源。脚本核对分区，导出更新后的 `updated/exefs` 和合并的 `updated/romfs.bin`。此版本工具在该样本上取 section 1。原报告有 14 项 GOOD、0 FAIL，镜像为 12,314,259,484 字节，前 8 字节小端值为 0x50。出现版本不匹配、分区校验错误或缺基底须停止。
3. `extract_romfs.py` 解析镜像文件表，写 `romfs-files.tsv`，把内容导出到 `updated/romfs/`。核对 `romfs-extraction-report.json` 的丢失、额外和尺寸异常项。原报告比对全部文件路径与大小，另作 15 个文件内容抽样，不代表整棵树已逐字节比对。
4. 这三个步骤不生成原调查的 `modules.json`、支持内容报告或解压分析镜像。用已核过的独立模块清单核对 NSO，再把相符的 `modules.json` 放在 `updated` 的父目录。可用 `cmp` 对照本机已有的 main 和 sdk 后复制对应清单。新环境没有原报告时可根据下一节独立核验的版本和摘要创建最小元数据。保留旧报告。工具不需要 `exefs-uncompressed`。
5. 若新工作区尚无输入，将已核验的 `updated` 与 `modules.json` 部署到下节的约定位置。已存在时不合并、不覆盖。备份用的 `.private/`、`logs/`、本体和补丁、合并镜像都不进入运行包。

## 2. 核对工作树

```text
references/repacks/switch_pack/
  modules.json
  updated/exefs/{main,sdk,main.npdm,rtld,subsdk0}
  updated/romfs/nativeNX/{arc,eng,loc,movie,sa,system,...}
```

`modules.json` 顶层为数组。生成器按 `name` 获取 `build_id`，比较 NSO 头 0x40 起完整 32 字节。下面列出本输入的最小字段，原清单还有段表和 BSS。不要用其他版本的文件套用这些值。

```json
[
  {"name":"main","build_id":"fb08f1d20fd1204fe7070672777f869b00000000000000000000000000000000"},
  {"name":"sdk","build_id":"cb8e7f9a74a4a854ff013489ecc1e8b0def23a75000000000000000000000000"}
]
```

```sh
G=references/repacks/switch_pack/updated
sha256sum "$G"/exefs/main "$G"/exefs/sdk "$G"/exefs/main.npdm
```

| 文件 | 原始文件 SHA-256 |
| --- | --- |
| main | `b3935415499549adaf4c0e89822831daa175cfd456a7990791c79be3997645ef` |
| sdk | `9a9b7035266637ee693a32da6b0fde54bda00e897bef05b1c8d8cda30f8ac8b0` |
| main.npdm | `bbd9ecdfc0d9787d4b9c9500f88c43eb5176ec357ac3ff59e140f18b8ae09d93` |

交接盘点得到 35,531 个文件、12,311,983,212 字节。含 14,511 个 ARC、11,999 个 GMD、1,972 个 GUI、1,778 个 TEX、512 个 OPUS。这里按外层文件扩展名统计。镜像包含表和对齐空隙，长度与文件总长不同。

## 3. 全量 ARC 导出或只校验

```sh
G=references/repacks/switch_pack/updated
run=build/arc-export-01
mkdir -p "$run"
/usr/bin/python3 -B tools/mhxx/evidence_run.py --out "$run/evidence" -- \
    /usr/bin/python3 -B -m tools.mhxx.extract_switch_arcs "$G/romfs" "$run/members"
```

只需校验时在末尾加 `--verify-only`，另取新目录。两种模式都会逐条解压和计算 SHA-256。非 ARC 的松散文件已经在 RomFS 树中，保留原目录即可。需要查单个归档时可执行 `python3 -B tools/mhxx/arc.py list "$G/romfs/nativeNX/loc/arc/title.arc"`，把 `list` 换成 `extract --max-member-size 67108864` 并追加新输出目录即可单独解包。

- 14,511 个容器均为 ARC 17，头长 12，表项 80 字节。解压标志 2，低 29 位给出输出长度。单项最大压缩长度 11,336,911 字节、解压长度 58,841,740 字节。全量工具只把输出上限调到 64 MiB，沿用 `arc.py` 对边界、重叠、zlib 流结束及精确长度的检查。
- 目标路径为 `members/<原相对路径>.arc/<五位序号>.<八位类型哈希>.bin`。以序号区分同名成员，保留 `members.jsonl` 中的原名、完整 80 字节键、摘要和长度。完整模式还从磁盘重读每个成员核验。有效完成标志为退出码 0 且存在 `complete.json`。预期 258,272 条，展开 19,048,021,304 字节。损坏或版本不同会中断，不能把部分输出当成全量。
- 本步适用于开发机研究和查缺。无需把这 19 GB 另复制到设备。要增加游戏内容，记录真实请求的路径和键，再按[启动成员格式](formats/boot-member-streams.md)和[建角格式](formats/title-player-creation.md)补转换与渲染。

## 4. 生成当前可部署子集

先按[构建说明](build-vita.md)准备局部 Python 包并完成 generate。保留该次 `R`、`PYTHONPATH`。下面一次执行会保留每一步的独立回执。

```sh
/usr/bin/python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/assets" -- \
    sh tools/vita/stage_title_assets.sh "$R/generated/manifest.json" "$R/assets"
```

| 阶段 | 输入和产物 | 检查点 |
| --- | --- | --- |
| cpu | `native_cpu_resources --boot-streams`，7 个指定 ARC | 根 SPK、英文本地化、标题、resident、装备消息，425 行。单步报告的 NOT_READY 表示单独的 CPU 目录尚不是完整运行资源 |
| textures | `stage_title_textures.py --full-mips` | 标题和字体 TTX，保留审核过的 mip 链 |
| remux、bake、stores、media | 用 /usr/bin/ffmpeg 复制流并前移 MP4 索引，再生成播放索引、媒体存储和目录 | movie00 从原片生成播放数据，movie06 从重封装文件生成。两者各保留 fast-start 容器供 IFile 使用 |
| bundle | `pack_v243_boot_resources.py --title-player` | 指定本轮生成清单、CPU、纹理、两个媒体目录。staging.zip 仅作中间输入 |
| offline | `offline_boot.py` | 展开 main/sdk 的 LZ4 段并校验，124 个 ARC 仅留头和表。v297 基础包 1,346 项 |
| creation | `pack_creation.py` | 112 个模型、1,104 个原语、肤色表、词典、起始装备、任务表、语音及部分村庄公共数据。v319 增量 5,880 项 |

基础包中 catalog/player 为 425/1,081 行，覆盖后为 **5,752/1,426 行**。覆盖会替换两个 MRSC 文件，基础包内的清单只描述基础层。端上检查完整 MRSC 哈希和行数。改变打包清单时同步检查 `native_cpu_store.c` 中的容量、键路由和摘要。禁止只改校验值掩盖提取错误。本次从 updated 重新构建后，逐项核验 SHA-256，覆盖包 5,880 项全部一致。基础包仅 boot-resource.json 中 inputManifests 下 cpu、generation、media 和 introMedia 的路径、长度和摘要不同，另 1,345 项一致。覆盖后 catalog.mrsc 的 SHA-256 为 `116900fef11d98718d8ea3f2d5a55adda7a8e434befa7680262679704d0df392`，player.mrsc 为 `08eafb947192eefe23d3289dfa3671b263f92cef19d96b012da03dba7123db05`。安装顺序、已验证包摘要和存档保护见[交接页](mainline-handoff.md)。

# tools/mhxx — 宿主对照工具：输入修复、资源解析、差分 oracle

**定位（重要）**：本目录是**宿主（Linux x86_64）侧**的差分／oracle／资源工具，**不是 PSV 可部署
运行时**，也不随 VPK 上设备。它们服务于一个目标：让 PSV 端的原码执行后端与资源桥有可信的对照
基线（正确性 oracle、资源 golden 哈希、原程序真实调用序）。

| 用途 | 是否属于 PSV 交付 | 说明 |
| --- | --- | --- |
| 输入修复与只读校验（`fix_inputs.py`、`verify_ivfc.py`、`verify_romfs.py`） | 否 | 冻结移植输入，产出哈希清单 |
| 资源解析／渲染（`arc`／`tex`／`mod`／`mrl`／`lmt`／`png`／`viewer`） | 否 | 给设备侧资源桥提供 golden 与字段规格 |
| CRO／CRS 静态图（`cro.py`、`cro_graph.py`） | 否 | 给设备侧运行时链接器提供段／重定位规格 |
| Unicorn 原码追踪（`code_boot.py` 等） | 否 | 确认"原程序在这一点的真实语义"，供 V1 后端对照 |
| lifter 叶函数 PoC（`recomp_leaf.py`） | 否（生成的 C 是候选） | 差分方法与生成物可进设备构建，结论只限被验证的指令 |

**宿主分析的许可范围**：只补"已被确认为移植阻塞"的点。**不再把千行检查器／host hook 数量当作
移植完成度**；主线里程碑见 [docs/psv-port-plan.md](../../docs/psv-port-plan.md)。

依赖：Python 3.11+ 标准库（无 numpy/Pillow）。所有输入默认只读，输出写到显式目录。
格式细节与验证边界见 [`docs/formats/arc-tex-mod-mrl-lmt.md`](../../docs/formats/arc-tex-mod-mrl-lmt.md)。

## 模块

| 文件 | 作用 |
| --- | --- |
| `fix_inputs.py` | 输入冻结：按 TMD 声明长度切 content0/1、重建 ExeFS、BLZ 重解 `.code`、写 manifest（旧文档中的“P0”编号即此步） |
| `verify_ivfc.py` | P0 只读：完整 IVFC 3 级哈希树逐块校验 + NCCH RomFS root 锚点（指数取 `0x18E` 整字节） |
| `verify_romfs.py` | P0 只读：RomFS 头/索引解析，与解包树逐文件路径／大小／内容哈希比对，并绑定 IVFC 报告哈希 |
| `test_ivfc.py`／`test_romfs.py` | 上述两工具的 unittest（26／27 项，含损坏注入与 CLI 边界用例） |
| `cro.py` | CRO/CRS 头、段、导入/导出、重定位表解析 |
| `cro_graph.py` | 110 文件引用图、匿名导入目标解析、候选函数与验证 |
| `arc.py` | ARC0 表解析、有界 zlib 成员解压（默认声明／压缩长度各 32 MiB 上限，拒绝截断流与尾随字节）、提取命名与冲突保护、全量头扫描 |
| `tex.py` | TEX 头、mip 表、ETC1/ETC1A4、4444/1555/8888/565/L8/LA8/BGR888 解码 |
| `mod.py` | MOD 头、primitive、28 B 顶点、triangle strip、材质表 |
| `mrl.py` | MRL 头 + section 1 资源路径（section 2 未解析） |
| `lmt.py` | LMT 容器清单（记录表；轨道未解码） |
| `png.py` | 仅用 zlib 的 RGBA8 PNG 写出 |
| `viewer.py` | `info` / `tex` / `render` 三个子命令；软件光栅化 + 纹理采样 |
| `selftest.py` | 全量 ARC 计数、样本计数、golden TEX 哈希、P0 manifest、端到端渲染 |
| `make_evidence.py` | 生成 `docs/evidence/viewer-2026-10-27/` 的 PNG 与 JSON |
| `recomp_leaf.py`／`test_recomp_leaf.py` | 只限 opaque ARM leaf `[AC58F0,AC5908)`：固定来源SHA／上游HEAD＋blob核验→真实lifter生成build内C→ARM11 Unicorn完整差分／独立manifest验证；20项新测试 |

## 独立 recomp-leaf PoC（HostPassed／SDKBuildPassed／Vita3KReportValidated／PhysicalDevicePending）

```bash
make recomp-leaf-test
make vita-recomp-probe
python3 -B tools/mhxx/recomp_leaf.py validate
# 可指定只读源路径，仍拒绝不同hash/HEAD；所有生成物只允许项目build目录：
python3 -B tools/mhxx/recomp_leaf.py generate --code /path/to/code.decompressed.bin --upstream /path/to/pinned/MHGURecomp
```

此工具使用已有 **Unicorn** 与 host C 编译器（不安装依赖）；不执行上游Makefile。
生成body来自经核验lifter的真实op输出，不是Python expected值或手写等效body；原bytes从不patch。
Host/Vita同leaf独立TU、noinline、禁LTO，Vita期望值来自独立原字节Unicorn oracle。
9组覆盖全部r0..r14、masked APSR、完整4K／guard、精确写事件、真实PC/T；只证明本6instr leaf。
8个C内存／Thumb边界负例与20项新unit通过；旧393同组＋20＝413，全目录470＋20＝490通过。
新文件／历史runtime组ruff、全tools CLI pyright、新py主动LSP通过；额外全目录ruff发现41项旧文件诊断，未扩范围修。
所有游戏生成C／ELF／VPK留 `build/recomp-probe/`，独立诊断不是原menu；无设备运行／部署。
来源许可与手动设备步骤见 [`recomp-probe/README.md`](../../src/platform/vita/recomp-probe/README.md)，
本轮日志／manifest／host diff／SHA见 [`recomp-leaf`](../../docs/evidence/runtime/recomp-leaf/README.md)。
该 PoC 与 acceptedBoot 无关：acceptedBoot 的**当前**停点是 SetPriority(0x862) 原型事务之后在 Thumb `0x1007C8` 读 `CONFIG_MEMORY 0x1FF80014`；`SVC08@12C23C` 是更早的历史门，不代表现在。

## 常用命令

```bash
cd /root/MHGU-Vita

# P0：可复现的派生输入（约 40 s；首次会复制 2.33 GB content0）
python3 tools/mhxx/fix_inputs.py

# P0 只读校验（不创建目录、不写任何文件；IVFC／RomFS 由下面两个专用工具单独覆盖）
python3 tools/mhxx/fix_inputs.py --verify-only

# P0 完整 IVFC 哈希树 + NCCH root 锚点（只读，main 约 11 s；报告不能与输入同路径）
python3 tools/mhxx/verify_ivfc.py --out docs/evidence/ivfc-full.json

# P0 RomFS 索引／内容全量交叉验证（只读；默认绑定 docs/evidence/ivfc-full.json 的镜像哈希）
python3 tools/mhxx/verify_romfs.py --out docs/evidence/romfs-index.json

# 两个新工具的单元测试（在 tools/mhxx 目录下运行）
cd tools/mhxx && python3 -m unittest test_ivfc test_romfs

# 资源自检（约 3 s；会跑两次小尺寸渲染）
python3 tools/mhxx/selftest.py

# P1A：CRO/CRS 静态引用图
python3 tools/mhxx/cro_graph.py

# 单个 ARC 概览
python3 tools/mhxx/viewer.py info \
  references/repacks/3ds_pack/romfs/arc/weapon/w07/119.arc

# 导出成员原始负载：输出名为 <成员路径>.<8 位类型哈希>，同名同类型再加 .<序号>；
# 已存在的目标文件不覆盖（报错），路径穿越／软链逃逸同样报错
python3 tools/mhxx/arc.py extract \
  references/repacks/3ds_pack/romfs/arc/weapon/w07/119.arc /tmp/arc119

# 导出全部 TEX 为 PNG
python3 tools/mhxx/viewer.py tex \
  references/repacks/3ds_pack/romfs/arc/enemy/em001_00.arc /tmp/em001-tex

# 渲染指定 MOD；--member 用名称子串过滤，--all 合并所有 MOD（谨慎）
python3 tools/mhxx/viewer.py render \
  references/repacks/3ds_pack/romfs/arc/weapon/w07/119.arc /tmp/render --yaw 30,90

# 证据包
python3 tools/mhxx/make_evidence.py
```

## 已验证

- ARC0：12,255 包／211,943 成员／271 类型哈希／flags 全 2／范围 0 越界。
- ARC 提取安全性：`test_arc.py` 17/17 通过（有界解压、截断流与尾随字节拒绝、路径与覆盖保护）；
  真实 `119.arc` 提取 6 个文件，同名 `ken119` 的 MRL／MOD 都保留——见
  `docs/evidence/arc-safety-test.txt`。
- CRO/CRS：110 文件全部通过；109 CRO 匿名导入 31,732、外部/内部重定位
  48,206/87,776；全文件匿名导入 33,451 全部落在目标段内、0 越界；图 234 边。
  这只是静态解析；未装载、未链接、未执行。
- TEX：5 个 golden 样本（ETC1/ETC1A4）解码哈希固定，并已目视核对。该哈希由本工具
  同一解码函数生成，属回归基线，没有独立解码器或 PICA 输出对照。
- MOD：武器 735 v／1,419 条带三角形候选（含退化）、怪物 6,877 v／14,076 候选、尾巴、
  stage 单 chunk 均可渲染。已实测非退化数：weapon `ken119` 854、`em001_00` 6,194，与
  header `totalPolygonCount` 精确相符（`mod.py` 当前不过滤退化三角形）。
- P0：content0/1 与 TMD 哈希一致；ExeFS 7,651,328 B 三成员校验通过；BLZ 代码
  12,996,608 B、SHA-256 `961dd77c…`；BSS `0x00D64BE0..0x00DD7144`。`fix_inputs.py`
  自身不遍历 IVFC；完整 IVFC 树与 RomFS 索引由下面的专用只读工具已完成。
- P0 完整 IVFC（`verify_ivfc.py`，新增）：`test_ivfc.py` 26/26 unittest 通过；main 镜像
  567,432 块全部检查、manual 532 块全部检查，均 0 不匹配，两个样本的 NCCH root 锚点都
  pass；内容单元指数语义为 **`0x18E` 整字节**（不是 `>>6` 位域；两样本该字节为 0）。
  整镜像 SHA-256：main `46064c0e6d3737362b6d55ba9d6e787533f6e4415dae0549ead7736cb78ace78`，
  manual `db54e7c232b7fb68e50f1b827c4a115797680695418fbc6ab8d5a72be528daad`。证据
  `docs/evidence/ivfc-full-test.txt`、`docs/evidence/ivfc-full.json`。
- P0 RomFS 索引（`verify_romfs.py`，新增）：`test_romfs.py` 27/27 unittest 通过；main
  13,762 文件／1,608 目录／2,301,600,166 B 全部路径／大小／内容哈希比对相等；manual
  1 文件／2,152,426 B 通过；missing／extra／size mismatch／hash mismatch 全 0；报告把
  重算的镜像哈希绑定到上述 IVFC 报告。证据 `docs/evidence/romfs-index-test.txt`、
  `docs/evidence/romfs-index.json`。本轮未重跑验证脚本，数字取自已有证据。
- P0 只读验证：`fix_inputs.py --verify-only` 在任何 `mkdir` 之前进入只读路径，从磁盘字节
  重算每个 derived content 的 SHA-256 比对 TMD 声明、把派生 ExeFS 头／成员比对 NCCH 声明与
  成员表、把 `code.decompressed.bin` 比对硬编码大小／哈希常量；`manifest.json` 的布尔标志
  仅作交叉引用，不作为证据。这是**新独立的哈希检查**，与下面 `selftest.py` 的 52/52 是两回事。
  证据 `docs/evidence/input-verify-only-test.txt`：`test_fix_inputs.py` 7/7 unittest 通过，
  真实样本退出码 0，运行前后 `references/derived` 树 stat 快照逐行一致（0 写入）。
  `--verify-only` 本身仍不覆盖 IVFC／RomFS 层级与运行期；它们已由上方 `verify_ivfc.py`／
  `verify_romfs.py` 单独验收（4 个套件 17／7／26／27 项各自独立，不加总为一个新总套件）。
- `selftest.py` 的 52/52（`docs/evidence/resource-selftest.json`，2026-10-27）只代表那次
  回归快照：P0 检查读 manifest 标志而不重算输出哈希，TEX golden 为同实现回归值。
  本文不声称最新全套复测；只读验证的 7 项测试属 `test_fix_inputs.py`，未跑总体套件，
  因此 52 这个数字不作增减。

## 未验证／不支持

- 游戏未运行；没有 PICA 捕获、PSV 真机、帧时；CRO 没有装载、链接或执行。
- `fix_inputs.py --verify-only` 只覆盖 TMD 哈希重算、ExeFS 头／成员表、`code` 大小与哈希常量；
  NCCH 解密与游戏运行仍不在任何只读工具范围内（完整 IVFC 树与 RomFS 索引已由
  `verify_ivfc.py`／`verify_romfs.py` 完成，见「已验证」）。
- MOD 三角形数为条带候选（含退化）；除两个已测样本外未做退化拆分。
- LMT 记录条数（30/26/18/26/17/1）是 0x40 等差探测的启发式，不是记录表规格。
- TEX colorType 6、L4、立方体；MRL section 2；LMT 轨道；MOD joint/蒙皮/压缩法线。
- stage 多 chunk 直接合并无效（缺放置/joint 变换），只能单 chunk 查看。
- 渲染是研究用软件光栅化，不是原渲染管线复刻。

## 证据

- `docs/evidence/resource-selftest.json`
- `docs/evidence/ivfc-full-test.txt`、`docs/evidence/ivfc-full.json`（完整 IVFC 树 + root 锚点）
- `docs/evidence/romfs-index-test.txt`、`docs/evidence/romfs-index.json`（RomFS 全量索引／内容交叉验证）
- `docs/evidence/arc-safety-test.txt`（ARC 有界解压与提取命名回归）
- `docs/evidence/input-verify-only-test.txt`（`--verify-only` 只读证明：7 项 unittest + 真实样本 + 前后 stat 对比）
- `docs/evidence/cro-graph.json`、`docs/evidence/cro-graph.dot`、`docs/formats/cro.md`
- `docs/evidence/viewer-2026-10-27/`（tex/mod/lmt/render 摘要 + PNG）
- `references/derived/3ds-baseline/manifest.json`

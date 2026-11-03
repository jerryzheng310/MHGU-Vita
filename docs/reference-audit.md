# 参考材料审计与证据边界

初次研究：2026-10-24；产物复审：2026-10-26；文档更新：2026-10-27。工作目录：`/root/MHGU-Vita`。

## 0. 本页在 PSV 移植中的位置

**定位**：**证据边界审计**——区分"本轮实测／上游自述／工程推断／计划待测"，以及目录迁移
留下的脚本路径缺陷。它的作用是在 PSV 实现阶段防止把上游 README 或旧报告当成事实。

**PSV 接入任务（贯穿）**：设备侧每一项实现决策，都必须能指回本文件认可的**实测**类证据，
或指回明确的"待验证"标记。上游自述（例如某个参考实现自称"fully playable"）**不能**作为
PSV 实现可行性、性能或正确性的依据。

**验收产物**：设备侧关键结论的证据类型标注（实测／推断／待测）随日志一起归档。

**本项目目标提醒**：这份审计服务于"在 PSV 上跑原版游戏"，不是"研究是否可行"。

## 记录规则

- **本轮观察：** 已实际读取的本地文件、执行的命令和编译器输出。
- **上游自述：** README、CHANGELOG、工具文档中的运行或覆盖率报告，本轮没有独立复现。
- **工程推断：** 从接口、架构和平台约束得出的判断，不等于已测结果。
- **计划／待测：** 后续阶段与预算，没有据此声称已支持 PSV。

研究按三层保存证据：初次源码／PFS0 观察、随后完成的解密与提取、此次基于实物的静态盘点。没有逐文件通读模拟器，也未完成全资源语义解析；没有将初次“只读外层”的范围继续当作当前状态。当时统计与证明范围见[历史解包基线备份](evidence/runtime/obsolete-goals-cleanup-v1/preimage/docs/mhgu-unpacked-baseline.md)，不作为当前移植目标或任务。

## 本地快照与目录

参考仓库 HEAD：`35015f1488eeabc226f815fbadc2f348ebb948f8`。

最新提交记录：`2026-10-22T14:06:19+03:00`，`0.10.0-test: self-hosted online server support, handheld present fix, mod host JIT fallback`。

本轮没有改动参考仓库。根项目起始状态有未跟踪 `.gitignore`，其中原有两条规则为 `docs/`、`references/`；本轮保留这两条规则，因此文档落盘但仍被 Git 忽略。

工具 hactool 固定到 `1d64a83450e025622f3468c28fc4164dad2c5ef6`，位于 `references/tools/hactool`。其 `main.c` 仅为 title keys 增加环境变量路径入口，属于已记录的本地改动；`SUYU-GURecomp` 则未修改。原 NSP 与用户密钥文件均保留，私有输入及原始日志不进入文档证据。

## 当前实际检查

| 证据 | 当前观察 | 不应推出的结论 |
| --- | --- | --- |
| [完成报告](../references/repacks/switch_pack/completion-report.json)、NACP／NPDM／CNMT | 1.4.0、AArch32；真实基底合并，目录提取完成 | 已运行游戏、签名真实性或全部 CNMT 条目齐备 |
| [模块报告](../references/repacks/switch_pack/modules.json)、[静态盘点](evidence/unpacked-analysis.json) | 四模块文件哈希重新核对，原段＋BSS 48.34 MiB；只有 main 相比本体文件不同 | 运行工作集仅 48 MiB、两版本地址兼容 |
| [a32cov main](evidence/a32cov/main.txt)、[sdk](evidence/a32cov/sdk.txt)、[rtld](evidence/a32cov/rtld.txt)、[subsdk0](evidence/a32cov/subsdk0.txt) | 本地 NSO、sweep 2；共 1,352,006 块，sdk 15 个未处理位置 | 动态覆盖完整、Cortex-A9 直接兼容或 PSV 能跑 |
| ARC 全量头／表与有界样本 | 14,511 包、258,272 记录、266 类型；265 小样本＋SPK 验证 | 全量 payload、模型／动画语义与跨包依赖已恢复 |
| SPK 索引 | 实际 58,841,740 字节 SPK；12,614 启发式记录、2,398 不同程序字节块 | shader 翻译成功、材质数量或活跃管线数量 |
| NPDM ACI0 | 42 个访问服务声明，无托管服务声明 | 实际调用清单或最小 HLE 实现范围 |

本次盘点脚本为 [analyze-unpacked.py](evidence/analyze-unpacked.py)，报告包含源 JSON 与资源索引 SHA-256、模块 ID／哈希和样本来源。它不读取 keys，不重做整份镜像哈希或全部资源解压。

## 3DS MHXX 当前复审

用户已完成手动解包，原来的密钥暂停状态已结束。当前产物在 `references/repacks/3ds_pack/`；[新复审](mhxx-3ds-pack-analysis.md)和[机器可读证据](evidence/reaudit-2026-10-26.json)替代旧报告中过度概括的“全部成功”。

独立 `.code`、banner、icon 与 ExeFS 成员哈希一致，解压代码为 12,996,608 B。109 个 CRO 和 `static.crs` 全部在 +0x80 有 `CRO0`，头与表范围可解析，旧“CRO 尚未解密”判断撤销。主内容副本多出 2,187,264 B，恰好拼入说明书内容；合成 ExeFS 的头部位于尾部，不能用于运行基线。BSS 应从 data 精确末尾起算；旧启发式代码计数不再当成可信覆盖率。

资源树 13,762 文件的名称／大小核对通过，7 个不同完整文件与镜像范围相符，12 个 IVFC 块抽样匹配；这些不是完整 IVFC 或全树内容哈希验证。另新增[ARC 报告](evidence/review-3ds-arc.json)：12,255 包、211,943 成员、271 类，目录与范围检查通过；武器／怪物／场景三个包的 632 成员解压和声明长度检查通过，语义解析仍待做。

当前选择 3DS 为优先验证主线，Switch 作对照；[总体实施计划](psv-port-plan.md)规定输入修复、模块／资源／设备实验及狩猎闭环门槛。没有本地游戏运行、动态工作集或 PSV 性能证据。

## 目录迁移与复现缺陷

实际目录从 `reference/{3ds_pack,switch_pack}` 迁至 `references/repacks/{3ds_pack,switch_pack}`。本轮修正 `docs` 正文链接、命令示例和 `docs/evidence/analyze-unpacked.py` 的默认目录；原产物、旧报告及历史命令保持原样。

| 文件／范围 | 当前问题 | 后续处理 |
| --- | --- | --- |
| Switch `unpack_pfs0.py`、`run_decrypt.py`、`extract_romfs.py`、`prepare_keys.py` | `output.parent.parent` 现得到项目的 references 目录，可能拼出重复 references | 接受显式项目根和独立输出目录，运行前显示输入解析结果 |
| 3DS `inspect_cia.py`、`carve_ncch.py` | 旧父目录层数导致源 CIA 路径错误 | 显式路径；切分时同时修复按声明长度停止复制 |
| 3DS `analyze_code.py` | PYLIBS 路径层数失效，另有控制流与统计问题 | 修定位后还需修发现器，不能只让脚本运行成功 |
| 3DS `make_extraction_report.py` 与两包 README | 仍有旧输出路径和旧结论；3DS README 的 `../../docs/` 现也失效 | 以新复审为当前事实；修复工具阶段同步更新产物文档 |
| `docs/evidence/a32cov/runs.json` 及原报告路径 | 记录当时真实命令 | 保留历史路径；当前复现路径见 Switch 静态基线 |

现有导出 exheader 为 0x400 B，包含 SystemControlInfo 和 +0x200 的 AccessControlInfo；签名 Access Descriptor 是后续另一结构，未包含在该导出中。原 `parse_metadata.py` 的字段命名和 BSS 页末算法均须修订。原 `walk_romfs.py` 还把 IVFC 上层哈希区计入文件数据范围，须限制为 level 3。

本轮未修改这些用户解包脚本和原报告，也未直接重跑可能覆盖产物的整套流程。独立只读复审脚本写入 `docs/evidence`；P0 在独立输出目录修复派生镜像并重建清单。

Switch 快速复核另确认：四个未压缩 NSO 哈希与旧模块报告一致；静态盘点绑定的 7 份源报告和四份 a32cov 日志哈希一致；35,531 个 RomFS 文件路径／大小全部相符、无额外文件。未重新计算全部资源内容哈希。3DS 复审脚本不包含 Switch 检查，两者不能混作一个脚本的覆盖范围。

新增本地核对：`a32disc.h` 的 `LoadNso` 要求 `NSO0`，发现器记录但不遍历 Thumb 目标；`a32_to_c.h` 第 1746 行将 `SWP` 标为未处理。它们说明现有工具不能直接接收 3DS `.code`，而且旧架构的指令也必须重新检查覆盖。

新增一手实现资料包括 [libctru 构建参数](https://raw.githubusercontent.com/devkitPro/libctru/master/libctru/Makefile)、[Arm ARM11 手册](https://documentation-service.arm.com/static/5e8e1cd9fd977155116a4a7a)、[libctru GSP 接口](https://raw.githubusercontent.com/devkitPro/libctru/master/libctru/include/3ds/services/gspgpu.h)、[citro3d](https://github.com/devkitPro/citro3d)及 [Azahar 装载器](https://raw.githubusercontent.com/azahar-emu/azahar/master/src/core/loader/ncch.cpp)。具体主张与来源在新文档中逐项对应，未把 homebrew 的 ABI 或封装方式套用到商业 MHXX。

## 本地源码证据索引

下表的行号对应上面的固定快照；链接指向工作区文件。L 编号用于正文回溯。

| ID | 文件与位置 | 观察及能支持的结论 |
| --- | --- | --- |
| L01 | [README](../references/SUYU-GURecomp/README.md)、[项目描述](../references/SUYU-GURecomp/.recomp.json) | 项目自述是 MHGU 1.4.0 ARM32→C，链接 suyu HLE 和 NVN→Vulkan；目标 Windows／Linux。可玩、覆盖率和 PC 性能为上游自述 |
| L02 | [mtf_shaders.py](../references/SUYU-GURecomp/tools/a32recomp/mtf_shaders.py)，开头格式说明与 `arc_entries/index_programs` | ARC／SPK／Maxwell 线索；此次已在真实 root.arc 上验证入口并运行索引，仍为启发式程序发现 |
| L03 | [a32_runtime.h](../references/SUYU-GURecomp/tools/a32recomp/a32_runtime.h)，第 58—113 行；[a32_host_runtime.c](../references/SUYU-GURecomp/tools/a32recomp/a32_host_runtime.c)，`host_ptr` 与访存函数 | 状态与宿主桥、页表访问、SVC 停驻、基本块链接；存在 64 位宿主布局断言 |
| L04 | [arm_recomp32.h](../references/SUYU-GURecomp/src/core/arm/recomp/arm_recomp32.h)，类说明；[实现](../references/SUYU-GURecomp/src/core/arm/recomp/arm_recomp32.cpp)，第 77—101 行及 `EnterFallback/RunFallback/RunThread` | 桥镜像同样写死偏移；线程、内核和客体内存依赖；Thumb／缺块／未翻译指令存在 JIT 路径 |
| L05 | [nvn_trace.h](../references/SUYU-GURecomp/src/core/arm/recomp/nvn_trace.h)、[nvn_rec.h](../references/SUYU-GURecomp/src/core/arm/recomp/nvn_rec.h)、[nvn_shadow.h](../references/SUYU-GURecomp/src/core/arm/recomp/nvn_shadow.h) | 命名函数发现、替代入口、状态记录与逐 draw 对照；记录接口仍绑定客体内存和地址 |
| L06 | [nvn_vk.h](../references/SUYU-GURecomp/src/video_core/renderer_vulkan/nvn_vk.h)、[nvn_vk.cpp](../references/SUYU-GURecomp/src/video_core/renderer_vulkan/nvn_vk.cpp)，`NvnEnv/TranscriptEnv`、shader cache、渲染器实现 | 替代渲染器直接依赖 Vulkan／SPIR-V 和桌面资源设施，不能作为 GXM 后端直接使用 |
| L07 | [arc_decompress.cpp](../references/SUYU-GURecomp/src/core/file_sys/arc_decompress.cpp)，`StoredSize/WriteStored/UnpackedArcFile`；[game_export.cpp](../references/SUYU-GURecomp/src/suyu/game_export.cpp)，第 505—513、3080 行附近 | 导出可重建 ARC，保留 zlib 流而使用 stored deflate；不是解析模型／动画／AI 的完整工具 |
| L08 | [game_settings.cpp](../references/SUYU-GURecomp/src/core/arm/recomp/game_settings.cpp)，第 41—42 行及各游戏参数 hook；[头文件](../references/SUYU-GURecomp/src/core/arm/recomp/game_settings.h) | 游戏 ID、MTF 模块名、版本相关参数和补丁线索；不证明获得完整引擎源码 |
| L09 | [a32disc.h](../references/SUYU-GURecomp/src/core/recompiler/a32/a32disc.h)、[a32_to_c.h](../references/SUYU-GURecomp/src/core/recompiler/a32/a32_to_c.h)、[a32emit.h](../references/SUYU-GURecomp/src/core/recompiler/a32/a32emit.h)，第 51、81、193—234 行附近 | NSO 代码发现、基本块转换、链接、C11 和浮点编译选项；保留指令执行模型 |
| L10 | [工具 README](../references/SUYU-GURecomp/tools/a32recomp/README.md)、[difftest.py](../references/SUYU-GURecomp/tools/a32recomp/difftest.py)、[functest.py](../references/SUYU-GURecomp/tools/a32recomp/functest.py) | 有指令／函数差分框架，未执行差分套件；a32cov 静态分析已单独在真实四模块上运行 |
| L11 | [core CMake](../references/SUYU-GURecomp/src/core/CMakeLists.txt)，第 1294 行附近；[Dynarmic CMake](../references/SUYU-GURecomp/src/dynarmic/src/dynarmic/CMakeLists.txt)，第 138、204、258、298 行附近；[host_memory.cpp](../references/SUYU-GURecomp/src/common/host_memory.cpp) | 当前 Dynarmic 宿主包括 x86-64／ARM64 等，没有 ARM32 宿主实现；内存代码采用桌面映射方式 |
| L12 | [fs_monitor_map.py](../references/SUYU-GURecomp/tools/a32recomp/fs_monitor_map.py)、[nvn_program_map.py](../references/SUYU-GURecomp/tools/a32recomp/nvn_program_map.py)、[pipeline_manifest.py](../references/SUYU-GURecomp/tools/a32recomp/pipeline_manifest.py) | 可把访问／程序记录映射到资源，适合后续观测、着色器盘点及回放样本组织 |
| L13 | [CHANGELOG](../references/SUYU-GURecomp/docs/a32recomp/CHANGELOG.md)、[AI_DISCLOSURE](../references/SUYU-GURecomp/docs/a32recomp/AI_DISCLOSURE.md)、[BUILDING](../references/SUYU-GURecomp/docs/a32recomp/BUILDING.md) | 上游说明新增渲染、网络、构建与测试过程；不是本项目在 PSV 上运行的证据 |

### L02

L02、L07、L08 现已与本地 main 的 MTF 模块标识、ARC 0x11、MOD／LMT／MRL／TEX 样本及 SPK 对应，支持 MT Framework NX 研究方向；精确内部版本及格式字段仍未知。没有用其他游戏的工具可用来替代本地解析验证。

### L03

L03／L04 中的布局要求是具体可复现的跨宿主问题。修复它不会自动修复其他平台依赖，也不能把一个布局实验称为完整 PSV 交叉编译。

### L05

L05／L06 建立了较好的图形观测与替代边界。现有记录携带地址和对象快照，完整离线捕获仍需额外设计资源内容及历史依赖的保存。

### L07

ARC 转换代码是可复用的容器与加载研究入口。它保留原引擎预期的 zlib 流语义；是否适合 PSV 仍取决于包体、I/O 和临时内存，不等同于恢复了内部资源格式。

## 文档与实现存在的时间差

| 旧描述／表面结论 | 当前快照的证据 | 本报告处理方式 |
| --- | --- | --- |
| 工具 README 称“尚未在 suyu 运行” | 根 README 和 CHANGELOG 已自述可玩与后续功能 | 将工具 README 的运行状态视为历史文字，不判为当前失败，也不当作本轮成功验证 |
| 工具 README 称尚无基本块直接链接 | `A32_CHAIN`、`a32emit.h`、运行时预算已存在 | 按当前实现分析开销，另要求测栈和调度 |
| 转换器开头旧注释称 NEON 尚未支持 | 当前转换器／运行时含 Advanced SIMD 辅助和实现 | 不按旧注释笼统判为“全部 NEON 不支持”；真实路径仍需覆盖统计 |
| 根 README 称 Linux 只在 WSL 测过 | CHANGELOG 0.9.0 自述已有原生 Linux 测试 | 当前只验证工具编译及离线分析，未运行完整程序 |
| 项目描述写“100% code coverage” | 运行时依旧保留缺块、未翻译与 Thumb fallback | 将其当特定版本／测试范围的上游声称，不能推导完全不需要 fallback |
| 历史 main 约 73 万块／500 MB C | 本地 main text 20,913,644 字节、静态发现 937,092 块，未生成整套 C | 原 text、静态块、生成 C 和目标机器码是不同指标，不能按比例互相替代 |

## 首次安装包外层检查（历史范围）

首次检查只读了 PFS0 头、条目表、名称表及选定 `.cnmt.xml`，当时未读取 NCA payload 或票据正文。其[清单 JSON](evidence/reference-inventory.json)保留为历史证据。用户后续提供密钥并授权解包，现已完成内容解密、ticket 输入准备、哈希校验及提取，不能再将历史限制套用为当前状态。

检查包括 magic、表长度、名称范围和终止、条目是否越界与是否重叠。两份包均有 7 个条目，PFS0 索引大小均为 464 字节。

| 包 | XML 类型／ID／整数版本 | PFS0 索引 SHA-256 |
| --- | --- | --- |
| 本体 | `Application / 0100770008DD8000 / 0` | `540729afb2eb77d0276afef548cc471d6a1289fe703d6b42f21d70cebc6e7643` |
| 补丁 | `Patch / 0100770008DD8800 / 262144` | `1d247ba86217487f348295d65ed42c720499fc9ac4d0425ce97cbb1d7e9a91fd` |

摘要覆盖 PFS0 头＋条目表＋名称表，**不是整个 NSP 的 SHA-256**。它不能证明 payload 完整、内容真实或版本可运行。

补丁 XML 所列的四个 DeltaFragment 缺失随后也由解密 CNMT 确认；当前 Program 的真实基底合并通过，未假定必须下载这些文件。游戏启动影响仍未测试，不能将静态合并成功扩大为所有内容路径已验证。

## 实际执行的编译与布局检查

### a32cov 宿主编译

在项目根目录执行：

```bash
g++ -std=c++17 -O2 \
  -I references/SUYU-GURecomp/src/core/recompiler/a32 \
  references/SUYU-GURecomp/tools/a32recomp/a32cov.cpp \
  -o /tmp/mhgu-a32cov
/tmp/mhgu-a32cov
```

编译退出码为 0。无参数运行打印 `usage: a32cov module.nso [--emit dir [--files N]]`，退出码 2，符合缺少输入时的使用提示。

这段是首次 CLI 冒烟记录。此次已重新编译同一工具，对真实四个 NSO 执行 `--sweep 2`，全部退出 0；命令和输出保存在 `docs/evidence/a32cov/`。共 6,877,314 个静态代码字，6,877,299 可翻译、15 个未处理，均在 sdk；四模块未发现 Thumb 目标。没有执行游戏、完整 C 导出、目标编译或差分框架，分类与实际可达性仍待验证。

### A32HostMem 声明布局

从 `tools/a32recomp/a32_runtime.h` 抽取原始 `typedef struct A32HostMem` 声明，用目标尺寸一致的整数 typedef 补齐类型，在不依赖系统头的情况下让 Clang 输出布局。复现脚本如下：

```bash
python3 - <<'PY'
from pathlib import Path
import re
s = Path('references/SUYU-GURecomp/tools/a32recomp/a32_runtime.h').read_text()
block = re.search(r'typedef struct A32HostMem \{.*?\} A32HostMem;', s, re.S).group(0)
pre = ('typedef unsigned int uint32_t;\n'
       'typedef int int32_t;\n'
       'typedef unsigned long long uint64_t;\n'
       'typedef unsigned char uint8_t;\n')
Path('/tmp/mhgu-a32-abi-probe.c').write_text(
    pre + block + '\nA32HostMem probe;\n'
    '_Static_assert(sizeof(A32HostMem)>0, "force layout");\n')
PY
clang --target=armv7a-none-eabi -mcpu=cortex-a9 \
  -fsyntax-only -Xclang -fdump-record-layouts /tmp/mhgu-a32-abi-probe.c
clang --target=x86_64-unknown-linux-gnu \
  -fsyntax-only -Xclang -fdump-record-layouts /tmp/mhgu-a32-abi-probe.c
```

两个布局命令均退出 0。[输出记录](evidence/abi-layout.txt)中的关键字段为：

| 目标 | `page_entries` | `chain_budget` | `hook_bits` | `sizeof`／对齐 |
| --- | ---: | ---: | ---: | --- |
| x86-64 | 56 | 96 | 112 | 120／8 |
| ARMv7 Cortex-A9 | 28 | 64 | 80 | 88／8 |

原头文件断言要求前者布局。由此可以具体推出当前运行时头不能不经修改直接用于 ARM32 宿主。本实验没有包含整个原始头文件，也没有检查 VitaSDK GCC 的全部 ABI 或实际链接；最终应在目标工具链复验，并同步所有镜像结构。

本轮 PATH 未找到 `arm-vita-eabi-gcc`；这只记录当前会话可用工具，没有推断机器其他位置不存在工具链。没有部署 PSV 程序或连接设备。

## 尚未验证的关键事项

| 事项 | 当前状态 | 后续证据 |
| --- | --- | --- |
| 本地包实际运行版本／Build ID | 静态元数据确认 1.4.0 与模块 Build ID，未运行游戏 | 仍需启动及行为日志 |
| 模块指令、大小及覆盖 | AArch32、段／BSS、真实模块静态盘点完成；动态覆盖未测 | 未处理位置反汇编、动态缺块／指令集兼容及目标成本 |
| 资源具体布局及依赖 | 35,531 文件、ARC 全量索引、266 类有界样本已盘点；语义未恢复 | TEX／MOD／MRL／LMT 解析、依赖闭包与跨样本验证 |
| 模拟 tick 与显示帧关系 | 未测 | 固定输入、时钟、状态和事件轨迹 |
| CPU／GPU／内存预算 | 文中均为设计目标 | 同场景 PC 观察与 PSV 真机测量 |
| 重编译逻辑可切分程度 | 未知 | 调用／对象图、写入集合、回调和线程边界 |
| 完整任务、存档和联机 | 未验证 | 最小狩猎闭环及后续覆盖集合 |

## 核对过的外部一手资料

以下资料访问／检索日期为 2026-10-24。未固定提交的上游网页和仓库会变化；正式实现时应再固定所用工具版本。

| 来源 | 本报告使用的事实及范围 |
| --- | --- |
| [Sony PSV PCH-2000 规格](https://sonyinteractive.com/jp/press-releases/2013/130909b/) | CPU、GPU、主存、VRAM、屏幕规格；不据此断言应用可分配量 |
| [Arm 官方 ARMv7-A 介绍](https://developer.arm.com/community/arm-community-blogs/b/embedded-and-microcontrollers-blog/posts/armv7-a---power-to-the-people) | Cortex-A9 的架构归属 |
| [Arm 除法支持说明](https://developer.arm.com/community/arm-community-blogs/b/architectures-and-processors-blog/posts/divide-and-conquer) | Cortex-A9 缺少原生 ARM／Thumb 整数除法支持；没有据此声称本地游戏一定执行此类指令 |
| [VitaSDK GXM 头文件](https://raw.githubusercontent.com/vitasdk/vita-headers/master/include/psp2/gxm.h) | GXM 接口及纹理格式枚举；不据枚举名称保证源资源可直传 |
| [VitaSDK 内存接口](https://docs.vitasdk.org/group__SceSysmemUser.html) | 内存分配／查询与不同池字段 |
| [VitaSDK samples](https://github.com/vitasdk/samples) | 后续最小平台验证的入口，本轮未构建 |
| [vitaGL README](https://raw.githubusercontent.com/Rinnegatamante/vitaGL/master/README.md) | OpenGL 子集到 GXM 的封装、shader 编译／缓存／ABI 配置；未实测其适用性 |
| [Conduit Vita README](https://github.com/TheOfficialFloW/conduit_vita/blob/master/README.md) | ARMv7 Android 程序加载、导入替代与补丁的实际项目模式 |
| [vita2hos](https://github.com/xerpi/vita2hos) | 项目方向为 PSV→Switch，不能反向充当本项目可行性证明 |
| [Capcom MHXX 官方产品信息](https://game.capcom.com/manual/MHXX/spec) | 3DS／New 3DS 版本存在；检索可见产品页，直接打开返回 403，未据此声称读取完整手册 |

参考项目 README／LICENSE 声明其代码许可与用户本地导出机制。后续复用代码时应记录逐文件许可和来源；生成游戏代码、游戏资源及工具本身需要分别确定发布范围。

## 复现和范围维护

历史解包参数、title keys 路径适配及 BKTR 参数差异见[原解包记录备份](evidence/runtime/obsolete-goals-cleanup-v1/preimage/docs/mhgu-unpacking.md)，不是当前任务。此次静态检查的输入哈希、工具构建与命令见 [a32cov manifest](evidence/a32cov/runs.json)，ARC 抽样及程序索引方法见[盘点脚本](evidence/analyze-unpacked.py)。

继续研究时，将 PC 行为、PSV 构建、真机测量及资源语义验证分别补入，不用静态报告替代这些证据。原解包报告保留其生成当时的范围，最新分析以本目录文档及新证据为准。

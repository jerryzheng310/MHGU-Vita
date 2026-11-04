# 当前实施计划（唯一有效队列）

目标与验收见[要求](requirements.md)，事实盘面见[实际状态](implementation-status.md)，基准细节见[MHGURecomp 基准复用](mhgu-recomp-reuse.md)。本页只列当前有效任务；旧逐函数修补排程与证明计划已删除，历史留在 `evidence/` 与 Git。

## 任务队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **接基准入口与生成管线**：定位匹配版本输入，复用生成器产出 C，建立 Vita 编译目标与静态函数表接入点 | 检查生成 C 与 ARM 对象；结合第 2—3 项完成静态链接，不改只读参考工程，不提交游戏文件／生成 C |
| 2 | **Vita 地址与内存规划**：替换基准的 `GUEST_BASE 0x10000000000`、2.5GB heap 与游戏码动态库（dlopen／LoadLibrary）形态 | 32 位 Vita 小内存下给出可运行的 guest 地址／堆／栈布局并落到代码 |
| 3 | **平台层接入**：实现 `runtime/platform.h` 的 `plat_*`（reserve／commit／protect、now_ns、exe_path、user_dir、error_box、crash_handler）的 Vita 版；关闭／不链接 `runtime/interp.c` | Vita 生产产物无解释回退符号；SDL3／Vulkan／shaderc／VMA／FFmpeg／pthread 依赖各有明确替换或真实实现 |
| 4 | **GXM ＋ 音／视／输入／文件**：原生 GXM 与本项目自写 shader；真实音频输出与同步；真实输入采样；原生文件与线程适配 | 审查接入代码、编译及产物；画面、声音与操作随第 5 项交用户实机确认 |
| 5 | **CG → 可操作原版菜单** | 用户实机确认：正常 CG 音画、可操作原版菜单带 BGM／音效。这是下一个正常实机节点 |
| 6 | 后续：选档 → 建角 → 进村，及存档读写与所需模块／资源 | 逐项以真实画面、声音与操作验收 |

## 生产入口替换（贯穿第 1—3 项）

当前根 `Makefile` 的 `vita-runtime` → `tools/vita/build_runtime.py` → `src/runtime/Makefile` 仍编 `backend_entry*`／`runtime_run*` 旧解码器，入口 `src/app/vita_main.c`。替换为基准生成函数后，须以实际构建配置与产物符号证明未再链接该后端；不以文档声明代替。

## 边界

- 复用优先：基准已有的原函数不在本项目重复手写；本项目既有手写模块的分类与保留理由见[基准复用](mhgu-recomp-reuse.md)，`references/` 始终只读。
- 不换游戏输入版本、不宣称 Switch 与 3DS 资源可互换；需要匹配输入时由用户确认／提供。
- 资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`、程序 VPK 与纯资源 ZIP 分开，本轮不变。
- 只做当前功能必要的编译／链接／最小核验；不新建测试基座、不扩报告工程、不发按函数停点的复测包。

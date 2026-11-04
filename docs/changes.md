# 变动记录

## 当前方向

- 以 `references/MHGURecomp`（只读，审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）为代码基准，直接复用其 AOT 生成器、runtime 与适用代码，不继续逐函数重复手写。
- **系统 API 统一为 Switch → VitaSDK 一条主线**：Switch MHGU 1.4.0 的 Horizon SVC 与 nnSDK（含基准 runtime kernel／HLE／services 的既有实现）对接 VitaSDK；图形按 Switch NVN 语义适配原生 GXM、shader 本项目自写；文件／线程／同步／时间／输入／音频按 Switch 接口语义接真实 Vita 能力。索引见 [Switch API 适配](compatibility/README.md)。
- 匹配输入已找到：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}` ＋ `modules.json`，资源 `updated/romfs/nativeNX/`；所有用户原件保留。
- 本轮 docs 清理：活动页只保留 Switch 主线表述，移除历史系统路线的当前索引与旧输入等待确认口径（原件留在 `evidence/` 与 Git）。构建入口 `tools/vita/gen_game.py` 与根 `Makefile` 的 `gen-game`／`vita-game` **已实际执行**，本地生成的 C 与 ARM 归档已存在（产物口径见[实际状态](implementation-status.md)）。
- 开发侧负责代码审查、Vita 交叉编译与产物检查；功能由用户上机确认，不扩建功能测试、夹具或证明工程，也不做基准 PC／Android 路线的重编译或运行对照。生产入口尚未替换，不把方向调整称作移植完成。目标、音频要求、资源路径与程序／资源分包约定不变。
- **本批（Feature，代码与本 docs 各自独立 commit）**：`make gen-game` 用基准原 `gen.py` 实际生成全部 main／sdk C（gamelib id `2fb783d264799f58`），`make vita-game` 以 Clang 23.1.3 的 ARM 前端＋VitaSDK sysroot／ABI 编出 384 个 ARMv7 硬浮点对象的 `libmhgugame.a`；生成依赖 `lz4` 只装进项目局部 `build/vita-aot-deps/python-v1`。生成代码的 2 条越界告警与归档内 67 个未解决外部符号原样保留；**归档不是最终链接、不是 VPK、无设备运行，不称完成游戏**。产物路径／SHA 与告警位置只写在[实际状态](implementation-status.md)。

## 历史

旧变动正文在 Git 历史中；原始输出、失败与设备记录保留于 `evidence/runtime/`、`evidence/static-native/` 及原构建目录，不再复制到当前计划。本轮清理前的文档原件保存在 `evidence/static-native/engine-entry-chain-v1/switch-api-doc-cleanup-preimage-v1/`。源码、游戏输入、参考工程、资源与历史产物未作清理。

当前任务见[计划](psv-port-plan.md)，真实盘面见[状态](implementation-status.md)。

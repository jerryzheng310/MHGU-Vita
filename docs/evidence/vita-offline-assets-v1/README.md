# 离线资源转换证据（texture 首阶段）

本目录记录离线转换的实际结果与边界。活动说明见 [docs/offline-assets.md](../../offline-assets.md)。

## 1. 工具与范围

- `tools/mhxx/vita_assets.py`：515 行，SHA-256 `33f2cfe9…`。CLI 为
  `build --romfs <已解包目录> --out <新目录> [--scope all|textures] [--arc <相对路径> ...] [--zip]`。
- 只读已解包目录，不支持 NCA／`ROMFS.bin`；原件只读，输入输出不互为祖先，输出已存在拒绝；
  失败不清理、不复用。
- `extracted/` 是开发机中间物，不入 ZIP；`native/textures/` 只有 GXM swizzled level 0 BC1／BC3
  payload＋JSON 元数据，不是 GXT／TEX；runtime native loader 仍 pending。
- `scopeComplete` 只表示当前选择成功；`gameComplete` 恒 false。CG／BGM／GUI／LMT 与完整
  game loader 未完成。

## 2. 实际结果

- v1（`native-m24d-build-v1`）rc2：父命令漏 `arc/`，见[路径诊断](native-m24d-path-diagnosis.md)；
  失败输出不复用。
- v2（`native-m24d-build-v2`）rc0：68 identities、43 converted、25 out_of_scope、
  0 failed／unsupported；native 16,103,936 B；ZIP 16,148,981 B／45 entries。
- inspect v1（`native-m24d-inspect-v1`）：独立全 SHA／CRC 通过；41 张 v64 地图 payload 逐字相同，
  2 张新增未用于旧场景；不扩大实机验收。
- 这些数字只对应 `nativeNX/arc/stage/m24d/a01.arc` 的纹理子集，不是完整游戏资源，
  也不是 `all=true` 完成。

## 3. 撤回与中断

- 5 文件 virtualRomFS 恢复候选已被用户否决：`fs.c`、`gen_game.py` 已精确恢复到
  `build/vita-mainline-return-v1/mainline-source-before` 字节（fs.c 73059 B
  SHA-256 `2ed2cb5e…`，gen_game.py 87749 B SHA-256 `7210429b…`）；`romfs.c/h` 是未编入的 WIP，
  保留但不属主线；IStorage 200／203／202 仍 error。
- archive132 被用户中断：`docs/evidence/vita-production-romfs-v1/archive-v1` 只有 `started.json`，
  无 `result.json`／`exit.txt`，无进程；不能称 SDK 构建或链接成功／失败，也没有可引用 rc；
  之后未重试。正式最后已核归档仍是 v131（414 对象）。详见
  [已撤回候选](../vita-production-romfs-v1/README.md)。
- 不复用失败或中断输出；不以 started-only 运行充当结果。

## 4. 接缝与诊断

- `nn::fs` ABI 已核：FileHandle 4 B；`OpenFile(r0=out handle, r1=path, r2=mode)`；
  `ReadFile(r0=out count, r1=handle, r2:r3=offset64, stack buf&size)`；
  `GetSize(r0=out64, r1=handle)`。`MountRom` 导入可用 `loader_find_symbol`＋`guest_call` forward；
  mount 名只有指针 `0x177AAE0`，具体字符串 unknown；ARC／TEX loader／callback unknown。
  依据 [sdk-file-abi-review.md](docs-before-finalize-v1/sdk-file-abi-review.md)。
- 不采纳该报告中“先加 MountRom 日志 forward 探针”的建议：用户不再扩探针。不硬猜对象布局，
  不把 native BC bytes 当 TEX／ARC 返回 guest。
- 工具诊断：`source=lsp` 有 7 个 PRIMARY Pyright（`sys.path`／`sys.stderr` 属性）＋2 个辅助 AST
  unchecked read；另有 import-order 提示。不写“仅辅助”或“lint clean”，不压 type-ignore 猜着隐掉；
  CPython 转换成功证明标准 `sys` 访问可执行，但工具诊断未 clean；两个 AST 点有上层 try 捕获。
  不把这些说成 SDK 错误。
- 子代理报告已复制到 `docs-before-finalize-v1`。其中撤回 writer 的 `cp` 快照与 `git status`
  属越权动作；原报告按原文保留，不改判为合规。过程叙述不外扩到用户文档。

## 5. 入口

- 活动说明：[docs/offline-assets.md](../../offline-assets.md)
- 撤回候选与 archive 中断：[vita-production-romfs-v1](../vita-production-romfs-v1/README.md)
- 实际状态：[docs/status.md](../../status.md) · [docs/plan.md](../../plan.md)

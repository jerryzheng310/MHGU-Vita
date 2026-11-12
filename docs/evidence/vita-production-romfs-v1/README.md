# 已撤回的虚拟 RomFS 候选，无完成的 SDK 构建

本目录只记录一个已撤回候选的实际过去结果，不表示该候选可运行或已接回主线。

## 1. 撤回结论

- 用户否决 virtualRomFS 恢复：PSV 不读取、不挂载、不构造 RomFS 镜像；原版 romfs 只作开发机离线
  输入；端上只直接读转换后的文件；不恢复 fsp storage。
- 5 文件候选的源码变更已撤回：`src/aot/runtime/fs.c` 恢复为 73059 B，SHA-256 `2ed2cb5e…`；
  `tools/vita/gen_game.py` 恢复为 87749 B，SHA-256 `7210429b…`；两者与
  `build/vita-mainline-return-v1/mainline-source-before` 实际字节一致。
- `src/aot/runtime/romfs.c`／`src/aot/include/romfs.h` 是未编入的 WIP，保留但不在主线，也不删除。
- `src/platform/vita/aot_main.c` 保留双 compile 模式的生产 boot 监管候选
  （SHA-256 `83592688…1f82`）；v64 诊断 main 体静态比对相同。该候选没有 SDK 验证。
- 当前 IStorage 200／203／202 仍 error；`fs.c` 仍忽略 `romfs_base`，不提供 RomFS 读取。

## 2. 实际过去结果

- `source-contract-v1`：rc0；记录 5 个源文件的实际 SHA／字节（aot_main、fs.c、romfs.c、
  romfs.h、gen_game.py）。
- `diff-review-v1`：rc0；差异显示候选曾把 RomFS 做成“索引表在 RAM、payload 读用户资源树”的
  virtual storage。这正是用户否决的形态，不能当实现依据。
- 这些结果只证明当时做了源码快照与差异记录，不证明构建、链接或运行成立。

## 3. 中断的 archive

- 用户中断 archive132。`archive-v1/` 只有 `started.json`（`tools/vita/gen_game.py archive
  --generated build/mhgu-gen/switch-1.4-v10 --out build/vita-aot-game/switch-1.4-v132 ...`），
  `stdout.bin`／`stderr.bin` 均为 0 字节，没有 `result.json`／`exit.txt`，没有进程。
- 因此不能写“SDK 构建成功／失败”或引用 rc；也没有重试。
- 正式最后已核归档仍是 `switch-1.4-v131`：414 对象、164,619,568 B、SHA-256 `782e1478…`。
  当前源码后续 boot 候选未 SDK 验证，不混标为 v132。

## 4. 活动入口

- [离线资源活动说明](../../offline-assets.md)
- [离线转换证据](../vita-offline-assets-v1/README.md)
- [实际状态](../../status.md) · [计划](../../plan.md) · [决定](../../decisions.md)

不把本目录的 source-contract／diff-review 当作可直接恢复的路线；不重启 RomFS storage 恢复。

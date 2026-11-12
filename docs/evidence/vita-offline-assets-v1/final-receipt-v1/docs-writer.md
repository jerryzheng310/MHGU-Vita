## Result
已将“PSV 不读／挂载／构造 RomFS；原版 romfs 仅离线脚本输入；端上只直接读转换文件”统一进 12 个活动页，并新增 2 个 evidence 页；删除“准备恢复 RomFS storage”队列，改为离线各类型 converter → 真实 ARC/TEX 入口与直接文件 HLE → 原版 boot/CG/声音/菜单。`docs/memory.md` 已重写为当前预算／显存／短授予边界，旧内存页原样归档；源码与转换脚本未改。

## Evidence
- Touched（整文件 1-N）：README 1-40、docs/README 1-40、status 1-65、plan 1-33、decisions 1-58、memory 1-32、offline-assets 1-63、archive/README 1-17、compatibility 1-27、v64-mainline-return 1-27、src/aot 1-53、src/platform/vita 1-28；新增 `docs/evidence/vita-offline-assets-v1/README.md` 1-59、`docs/evidence/vita-production-romfs-v1/README.md` 1-40。`docs/mhgu-recomp-reuse.md` 未改（3844 B，byte-identical）。
- SHA-256 前缀：README `cefb85a4…`、status `a613590a…`、plan `1de8d453…`、decisions `799a5454…`、memory `086a5174…`、offline-assets `6997f967…`、新 offline evidence `38af5ae5…`、prod-romfs evidence `11e2200c…`。
- 已核：13 个预改文档与 `build/vita-offline-assets-v1/docs-before-finalize/manifest.json` 全 SHA 一致；fs.c `2ed2cb5e…` 73059 B、gen_game.py `7210429b…` 87749 B、aot_main `83592688…1f82`、tool `33f2cfe9…` 515 行；v131 414 对象／164,619,568 B／`782e1478…`；archive-v1 `started.json` 827 B＋0 字节 stdout/stderr，无 result/exit。
- 本地链接检查无坏链。未跑 build/generate/test/lint/network/service/Git；无源码／脚本改动；无二次 edit。未跑：直接文件 HLE、真实 loader/callback 定位、CG/BGM/GUI/LMT converter、boot/CG/菜单实机验收。

## Open questions
- `docs/vita-smoke-test.md` 不在可写 13 文件内，仍要求设备资源树保留 `romfs/` 层级，与“端上只直接读转换文件”冲突；需父决定是否另行更新。
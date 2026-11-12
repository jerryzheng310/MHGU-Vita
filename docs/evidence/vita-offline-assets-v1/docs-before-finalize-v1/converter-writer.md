## Result
已新增 2 个文件，未改任何现有文件。`tools/mhxx/vita_assets.py`（515 行，SHA256 `33f2cfe9ea96baac96e85a7a11ab7939a2be00868fd26e0436387215f5111b52`）实现 `build --romfs ... --out ... [--scope all|textures] [--arc REL ...] [--zip]`：ARC/loose 全量 inventory、完整 SHA256 `extracted/`、仅 BC1/BC3 level0 GXM swizzled `native/`、manifest/summary/errors、scope_complete 与 ZIP 校验。`extracted` 只是开发机中间物，不入 ZIP；`scope all` 遇未知/non-TEX 不 complete；`gameComplete` 恒 false。`docs/offline-assets.md`（73 行，SHA256 `679ec550387b412cfd6b33c578b60b27c2734e2c90b30316382a915b50742731`）说明实际输出、仅支持 BC1/3 level0、subset/full 运行、失败不产 ZIP、原件只读、镜像 input 不支持、CG/BGM/GUI/LMT 未转换、无 runtime ROMFS 且 native loader/HLE pending；payload 不是 GXT/TEX，也未接通原 game。

## Evidence
未主动运行 converter/build/test/lint，仅只读检查：`wc -l` => 515/73；`sha256sum` => 上述两哈希。checker 原始提示：docs 为 “Markdown clean”；`vita_assets.py` 仍显示 “L35: Import block is un-sorted or un-formatted → from arc import Arc, ArcError”，以及 7 条 `reportAttributeAccessIssue`（L33/L433/L437/L470/L504+2，涉及 `sys.path`/`sys.stderr`）未解决，按父指示归为辅助误报、不压 type-ignore、不称 lint clean。首轮 LSP 问题已按 GO 修复：`TextIO|None` + assert、`extracted` 新写 `.part` 发布前 length+SHA 回读；native `.part` 校验保留。

## Open questions
none
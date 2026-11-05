# tools/aot — 本项目维护的 AOT 生成器副本 / maintained AOT generator copies

- 来源 / source: `references/MHGURecomp` @ `c25f1c8`（`tools/gen.py`、`tools/lifter.py`、`tools/neon.py`、`tools/nso.py`、`LICENSE`）。
- `LICENSE` 是上游 MIT 原文，随副本原样保留，未改动。
- `neon.py` / `nso.py` 与参考原件逐字节相同，本切片未改。
- `gen.py` 增加显式原指令策略 `--original-instructions`（默认 False，保持 reference 默认行为）：Lifter 照常先解原 word，44 个已知 site 始终校验 expected word／原 kind／cond，仅 `ins.code=patch[1]` replacement 条件化；原 PATCHES／EMJUMP 地址表不新增 case，不手写游戏函数、不改 GenC，`Unsupported`→`rt_udf`、invalid 寄存器对 guard、musttail／intrinsics／CPU 布局／assert／SDK `--hle` 入口保持；原指令执行与上游注入 patch／HLE 不同。参考源不动，MIT 保留。
- `lifter.py` 的通用越界修复：`extra_ldst` 的 LDRD / STRD（`L==0`）分支中 `rt` 只有 4 位，`rt == 15` 时
  `rt+1` 会发射不存在的 `c->r16`；现在在发射任何 LD/ST/写寄存器之前 `raise Unsupported(...)`，
  由 `gen.py` 既有的捕获逻辑落成 `rt_udf` trap。不扩 `Cpu.r`、不用 `-Wno-*` 掩盖、不新增“成功返回”。
- 该 guard 只覆盖这一处明确的双字数组越界：不改 signed byte/half、不改 PC literal folding，
  也不宣称 literal pool、全部 ARM 指令合法性或 noreturn 边界已经解决。
- `lifter.py` 的 SWP／SWPB 发射另改接 `mhgu_aot_atomic_exchange`，不再直接对 `G2H` 指针操作。
- `references/` 仍然只读：`gamelib_entry.c`、`hle_symbols.txt` 等基准输入继续从参考树读取；游戏代码使用同目录的 `src/aot/include/` 本地头组，CPU 访存接 Vita 后端。
- 构建入口 / build entry: `tools/vita/gen_game.py` 从本目录的 `gen.py` 生成（`make gen-game` → `make vita-game`）；
  `gamelib_id` 哈希实际使用的本地工具、头与参考输入；具体清单由构建器记录，不使用参考树的旧 CPU 头冒充本地头。
- 这里运行 Python 只是主机构建步骤：没有 PC/Android 对照编译，没有设备运行测试；
  生成的 C 与 ARM 静态 archive 不等于最终 ELF/VPK，游戏可用性由用户在设备上确认。

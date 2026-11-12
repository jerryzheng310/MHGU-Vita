## Result
结论：**不是 oracle 模板/伪编译**。`debug_ui_gxp.h` 的 308/320 B 数组与 `build/vita-gxp/debug-ui-v1/ui_menu_{v,f}.gxp` 逐字节相同；项目证据保留了实际 argv、exit=0、空 stderr 和 GXP SHA256，hash 与当前文件一致。GXP 是真实 SceShaccCg 3.0.0（r13225）ARM ELF 在 Unicorn/Cortex-A9 下执行 `sceShaccCgCompileProgram` 的产物；open-shacccg 的 oracle harness 无 corpus 查表，其自带 clean-room 后端另有真实 USSE 编码器但本次未用。`libshacccg.elf` 是 SUPRX 的 ELF 提取；`oracle.elf` 只是 27 个 import stub 的 81 字节 SVC 补丁副本。

## Evidence
- **头文件/产物**：`src/platform/vita/debug_ui_gxp.h:1-2` 注释称 SceShaccCg 3.0 offline oracle；VS 数组 `:6-33` 308 B，FS `:35-63` 320 B。两者分别与 `ui_menu_v.gxp`（SHA256 `c54bb840…e0702`）、`ui_menu_f.gxp`（`68adc681…2b9e0702` 前缀 `68adc681`）逐字节相等；头文件 SHA256 `362fad5d…`，见 `build/vita-aot-game/switch-1.4-v121/manifest.json:15551`。`gxm_menu.c:865/872` 直接注册；`gxm_scene.c:3420/3427` 也引用同一对数组（仅符号事实）。
- **编译记录**：`docs/evidence/static-native/engine-entry-chain-v1/aot-gxp-debug-ui-v1/result.json:4-8` 为 argv；`:16` `child_returncode=0`；`:32` `exit_record=0`；`exit.txt` 为 `0`，`stderr.bin` 0 B。`stdout.bin:1` 打印 “SDK 3.0.0 … shacc r13225”；`:3-6` VS 308 B + `c54bb840…`；`:7-12` FS 320 B + `68adc681…`；`:13-14` 两条 sha256sum。
- **入口/真编译**：历史 argv 用 `/root/test/WineVita/biko3-vita/tools/assets/compile_gxp.py`（62 行通用 wrapper；`:8` 默认 ROOT=`/root/test/WineVita/toolchains`，不读 biko 资源）；`:52` `Oracle(libshacccg.elf, shacc-imports.json, shacc-traps.json)`；`:55` `compile_source`；`:62` SHA256。`open-shacccg/tools/oracle/unicorn_oracle.py:487` 的 `compile_source` 在 `:515` 调用 `call_export(0x66814F35, …, max_insn=200_000_000)`（`0x66814F35` 即 `sceShaccCgCompileProgram`），`:518-522` 从返回 struct 读 `program_ptr/size` 得 GXP；`:274` 仅内存替换 import trampoline；全文件无 `corpus` 引用。故不存在按 source hash 返回预存 GXP 的路径。
- **模块锚点**：`libshacccg.elf` SHA256 `93f91c98…`，3,403,824 B，恰等于 `SceShaccCg/libshacccg.suprx[0x1000:]`（SUPRX SHA256 `188adb8c…`，3,407,920 B；与 `biko3-compiler.json:2`、SceShaccCg README 公布值一致）。`biko3-compiler.json:3-4` 的 harness revision `26da8ebc…` 等于 open-shacccg 的 `git HEAD`，unicorn 2.1.4 已装。`libshacccg.oracle.elf` SHA256 `d6fa763e…`，同尺寸，81 B/27 处不同，每处 3 B：`0000e0e3`(`mov r0,#0`)→`010000ef`(`svc #1`)，`1eff2fe1`(`bx lr`) 保留；首处 VA `0x8100107c` 对应 `shacc-traps.json` 首项 `stub_va`。两个入口都用 `libshacccg.elf`，不用 `oracle.elf`。
- **USSE/替代实现**：`gxp_info.py` 读得 VS GXP v1.5，5 条 primary @`0xc0`（如 `0x38800d2183080080`、`0x40800dbcaf998002`）；FS v1.5，5 条 primary @`0xc4`（如 `0xf800094000000000`、`0x40c00dbcff998002`）；`compiler=0x00033a90`。是真实指令字，不是空模板。open-shacccg 自身：`README.md:5` 明确不猜机器码、未验证 lowering 报错；`src/backend/program_builder.hpp:9-11,22` 经 `usse::encode_semantic` 追加真实 64-bit words；`src/usse/usse.cpp` 有 `encode_*`。故其 clean-room 路径确有 USSE 发射器，但不是本次 GXP 来源；覆盖面见 `README.md:222` 的 30/64 基线。

## 可复现命令（未运行）
```bash
cd /root/MHGU-Vita && mkdir -p /tmp/gxp-repro
/usr/bin/python3 /root/test/WineVita/biko3-vita/tools/assets/compile_gxp.py \
  build/vita-gxp/debug-ui-v1/ui_menu_v.cg --stage vertex --out /tmp/gxp-repro/ui_menu_v.gxp
/usr/bin/python3 /root/test/WineVita/biko3-vita/tools/assets/compile_gxp.py \
  build/vita-gxp/debug-ui-v1/ui_menu_f.cg --stage fragment --out /tmp/gxp-repro/ui_menu_f.gxp
sha256sum /tmp/gxp-repro/ui_menu_v.gxp /tmp/gxp-repro/ui_menu_f.gxp
# 期望 c54bb840… / 68adc681…；换自己的 .cg 只改第一个参数，--stage 取 vertex|fragment
```
仅用允许的 toolchains 时，等价入口为 `/root/test/WineVita/toolchains/shacc_host.py <own.cg> --stage fragment --out …`；它不做 level-2 诊断退出，输出后自行 `sha256sum`。已存在 deps：`/usr/bin/python3` 3.14.8、unicorn 2.1.4、`toolchains/{libshacccg.elf,shacc-imports.json,shacc-traps.json}`、`open-shacccg/tools/oracle/unicorn_oracle.py`；capstone 不需要（未被 import）。不联网、不装包。

## 不可证/边界
- `/tmp/ui_tri_v.cg`、`/tmp/ui_quad_f.cg` 原件未保留；`build/` 被 `.gitignore:30` 忽略，`.cg/.gxp` 无 git 历史。当前 `.cg` 的 mtime/大小与记录一致，但按指令未重编译，“当前 `.cg` 必产出同 hash”未 fresh 验证。
- `gxp → C 数组` 的转换脚本未留；只能证明数组与 GXP 内容逐字节相同。
- 只能证明微码来源/编译链，不证明 PSV 上 USSE 实际执行；PSV v58 的 clear/无颜色写入仍是运行时问题。本次只审 debug UI 两段（虽 `gxm_scene.c` 也引用）。

## Open questions
none
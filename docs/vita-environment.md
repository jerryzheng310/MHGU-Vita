# Vita 开发环境

> 本页保留旧环境调查。v320 使用 [开发环境与构建](build-vita.md)，其中包含本机参考库版本、头文件覆盖和打包命令。

## 工具与边界

- VitaSDK：`/usr/local/vitasdk`（`arm-vita-eabi-gcc`、`arm-vita-eabi-ar`、`vita-elf-create`、
  `vita-make-fself`、`vita-mksfoex`、`vita-pack-vpk`）。
- 项目局部 newlib 头覆盖：`build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8/`（SDK 自带的
  `arm-vita-eabi/include/sys` 为空）。编译用显式路径，不改全局 SDK，不把宿主 glibc 头带进 ARM 构建。
- 项目局部 Python：`build/vita-aot-deps/python-v1`，只装生成器需要的 `lz4`；依赖不进 VPK。
- 代码基准：只读 `references/MHGURecomp`，见[基准复用](mhgu-recomp-reuse.md)。
- 游戏输入与资源（只读）：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`、
  `references/repacks/switch_pack/modules.json`、`updated/romfs/nativeNX/`。
- GXM 调用方式可参考 `/root/test/WineVita/biko3-vita`；不复制其 shader、GXP、内嵌程序数组或游戏逻辑。
  `/root/test/WineVita/toolchains` 仅作离线 shader 工具，不进 VPK。

## 构建

编译器组合：**Clang 23 作 ARM C 前端**（`MHGU_CC=/usr/bin/clang`），目标 ABI、sysroot、头与
`arm-vita-eabi-ar` 全来自 VitaSDK。VitaSDK 自带 GCC 10 编不了生成 C（`musttail` return 与
`__builtin_bitreverse32`），因此不改上游代码而换前端。

```bash
# 1) 生成 C（输出到全新目录，拒绝已存在目录）
make gen-game PYTHON=/root/MHGU-Vita/build/vita-aot-deps/python-v1/bin/python \
      MHGU_GEN_OUT=build/mhgu-gen/new-example

# 2) 归档：生成 C → ARMv7 VFP hardfloat 对象 → libmhgugame.a
/usr/bin/python3 tools/vita/gen_game.py archive --generated build/mhgu-gen/new-example \
      --out build/vita-aot-game/new-example --vitasdk /usr/local/vitasdk --cc /usr/bin/clang --jobs 4

# 3) 链接：入口单独严格编译 + --whole-archive + 真实 SDK CRT／库 → production ELF（只静态核查）
/usr/bin/python3 tools/vita/gen_game.py link --archive-dir build/vita-aot-game/new-example \
      --out build/vita-aot-game/production-new-example --cc /usr/bin/clang \
      --vitasdk /usr/local/vitasdk \
      --newlib-headers build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8
```

- `GEN_CFLAGS` 只增 `-fshort-enums`，生成 C、Native 运行时与入口统一按短枚举 ABI 编。
- `archive` 支持 `--jobs 1..4`（默认 1，实际用 4）；`generate`／`link` 没有该参数。
- 每次运行都要全新 `--out`；旧 gid 或源／头集合与哈希不匹配会在写输出前拒绝。
- `link-report` 的 `linked` 只表示 linker rc 0；符号、区段、map、反汇编另行核查。

## GXM 与 shader

- `src/platform/vita/native_gxm.[ch]`：真实 `sceGxmInitialize`、五块私有内存、GPU 映射、
  context 所有权；参数缓冲 ≥1 MiB（`0x40000` 会被驱动拒），DEFAULT 上下文。
- 格式与初始化约束（ETC1 需 `EXTENDED_FORMAT` 且被真机拒绝、UBC3 已被接受、PVRTC 未测）见[纹理路线](textures.md)。
- shader 用 Cg 写，主机侧经 `open-shacccg` 离线编成 GXP（`/root/test/WineVita/toolchains/` 的 pinned
  模块＋`biko3-vita/tools/assets/compile_gxp.py`）；Vita 上不跑编译器。

## 当前构建与产物

产物身份（归档、ELF、VPK 的字节数与 SHA）只写在[实际状态](status.md)，本页不重复。原始 SDK 环境
观测记录见 `docs/evidence/runtime/`。

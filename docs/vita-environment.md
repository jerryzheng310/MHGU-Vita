# Vita 开发环境

## 工具与边界

- VitaSDK：`/usr/local/vitasdk`，使用其 `arm-vita-eabi-gcc`、`vita-elf-create`、`vita-make-fself`、`vita-mksfoex`、`vita-pack-vpk`。
- 项目局部真实 newlib 头覆盖：`build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8/`。编译使用显式工具路径，不改全局 SDK，不把宿主 glibc 头带入 ARM 构建。
- 代码基准：只读的 `references/MHGURecomp`（Switch MHGU 1.4.0 的 32 位 ARM→C），见[复用地图](mhgu-recomp-reuse.md)。其桌面／Android 依赖不能直接当作已具备的 Vita 能力。
- 游戏输入与资源（只读、原件不动）：`references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}`、`references/repacks/switch_pack/modules.json`、资源 `references/repacks/switch_pack/updated/romfs/nativeNX/`。
- GXM 调用与构建方式可参考 `/root/test/WineVita/biko3-vita`；不复制其 shader、GXP、内嵌程序数组或游戏逻辑。
- `/root/test/WineVita/toolchains` 仅作离线工具，不进入 VPK，不扩展其他项目参考。

## 生成与构建入口（候选，未执行）

`tools/vita/gen_game.py` 与根 `Makefile` 的 `gen-game`／`vita-game` 调用基准原 `gen.py`，在 fresh build 目录外置输出全部生成的 C 与静态函数表，并连同基准 `tools/gamelib_entry.c` 编成 `libmhgugame.a`（静态归档，不是 ELF／VPK）。**尚未运行，既无本地生成的 C，也无 ARM 归档，不称已通过。** 主机 Python 只是构建步骤，不是功能验收。

## GXM 与 shader

SDK 提供 `psp2/gxm.h` 及 GXM stub。参考工程使用 `SceDisplay_stub`、`SceGxm_stub`，通过 shader patcher 注册／创建 vertex、fragment program 并绑定 uniform；本项目编写自己的 shader。

已有离线调用方式是经 `tools/assets/compile_gxp.py` 与 `open-shacccg/tools/oracle` 调用 SceShaccCg。工具部署记录见[原记录](evidence/runtime/shader-environment-confirmation-v1/toolchain-observed-v1.json)，不据此宣称本项目图形已实现。

## 当前接入状态

系统 API 只按 Switch 侧接：Horizon SVC、nnSDK 与基准 runtime kernel／HLE／services 对接 VitaSDK，角色索引见 [Switch API 适配](compatibility/README.md)，当前**全部待实现接入**。`plat_*` 是 OS 抽象接口；图形、音视频和输入还有各自后端，不能只实现 `platform.h` 就称移植完成。基准的 SDL3、Vulkan、shaderc、VMA、FFmpeg、pthread 依赖需按 Vita 能力适配；其 PC／Android 路线已有社区验证，本项目不做重编译或运行对照。

当前生产仍是旧解码执行器，尚未接入基准生成代码，见[状态](implementation-status.md)。原始 SDK 环境记录见[原记录](evidence/runtime/requirements-gpu-environment-v1/environment-observed-v1.json)。

资源根保持 `ux0:/data/mhxx/data`，日志保持 `ux0:data/mhxx`（只是目录名）。程序与资源分开交付，方式见[实机确认](vita-smoke-test.md)；功能验收由用户在实体 PSV 上确认。

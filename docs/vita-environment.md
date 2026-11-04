# Vita 开发环境

## 工具与边界

- VitaSDK：`/usr/local/vitasdk`，使用其 `arm-vita-eabi-gcc`、`vita-elf-create`、`vita-make-fself`、`vita-mksfoex`、`vita-pack-vpk`。
- 项目局部真实 newlib 头覆盖：`build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8/`。编译使用显式工具路径，不改全局 SDK，不把宿主 glibc 头带入 ARM 构建。
- 代码基准：只读的 `references/MHGURecomp`，见[复用地图](mhgu-recomp-reuse.md)。其桌面／Android 依赖不能直接当作已具备的 Vita 能力。
- GXM 调用与构建方式可参考 `/root/test/WineVita/biko3-vita`；不复制其 shader、GXP、内嵌程序数组或游戏逻辑。
- `/root/test/WineVita/toolchains` 仅作离线工具，不进入 VPK，不扩展其他项目参考。

## GXM 与 shader

SDK 提供 `psp2/gxm.h` 及 GXM stub。参考工程使用 `SceDisplay_stub`、`SceGxm_stub`，通过 shader patcher 注册／创建 vertex、fragment program 并绑定 uniform；本项目编写自己的 shader。

已有离线调用方式是经 `tools/assets/compile_gxp.py` 与 `open-shacccg/tools/oracle` 调用 SceShaccCg。工具部署记录见[原记录](evidence/runtime/shader-environment-confirmation-v1/toolchain-observed-v1.json)，不据此宣称本项目图形已实现。

## 当前接入状态

MHGURecomp 的 SDL3、Vulkan、shaderc、VMA、FFmpeg、pthread 依赖需要按 Vita 能力适配。`plat_*` 是 OS 抽象接口；图形、音视频和输入还有各自后端，不能只实现 `platform.h` 就称移植完成。

当前生产仍是旧解码器，尚未接入基准生成代码，见[状态](implementation-status.md)。原始 SDK 环境记录见[原记录](evidence/runtime/requirements-gpu-environment-v1/environment-observed-v1.json)。

资源根保持 `ux0:/data/mhxx/data`，日志保持 `ux0:data/mhxx`；旧 3DS 输入与包只保留，不作为基准版本兼容的依据。程序与资源分开交付，方式见[实机确认](vita-smoke-test.md)。

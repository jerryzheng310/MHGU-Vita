## Result
浮点按值外部调用 ABI 已闭合：本项目的 `gxm_scene.o` 是 hard-float（实参走 VFP 寄存器），SDK 本机 GCC 也配置为 `--with-float=hard`，且随 SDK 发布的 `libvitaGL.a(gxm.o)` 对同一 `sceGxmSetViewport` 同样用 s0–s5 调用，故该 ABI 不解释 Draw=0/回读 CPU-clear。链接命令与 gen_game.py 均无 `--no-warn-mismatch`（各 0 次）；但“能链接”确实不能当证明——`libSceGxm_stub.a` 的 stub 成员没有 `Tag_ABI_VFP_args`，ld 在该边界无从比对。唯一 unknown：`gxm.h` 无 pcs/ABI 属性、本机无 Sony 固件 ABI 正式文档，固件端“显式规定”只能由 SDK 配置与 SDK 预编译调用方推定，非文档直证。

## Evidence
- `/root/MHGU-Vita/tools/vita/gen_game.py:108-121` 原文：`--target=armv7a-none-eabihf, -mthumb, -mfpu=neon and -mfloat-abi=hard repeat what the VitaSDK toolchain reports as its own defaults`；`GEN_CFLAGS = ['--target=armv7a-none-eabihf', ..., '-mfpu=neon', '-mfloat-abi=hard', ...]`；`:261` `LINK_CFLAGS = ('-march=armv7-a', '-mtune=cortex-a9', '-mthumb', '-mfpu=neon', '-mfloat-abi=hard')`。
- `build/vita-aot-game/switch-1.4-v126/compile-report.json` 的 `src/platform/vita/native_gxm.c`/`gxm_scene.c` 项 argv 原文：`/usr/bin/clang-23 --target=armv7a-none-eabihf ... -mfloat-abi=hard ... --sysroot=/usr/local/vitasdk/arm-vita-eabi`，`compilerRc: 0`。
- `build/vita-aot-game/diagnostic-scene-v126/link-report.json` `link.argv`：`/usr/local/vitasdk/bin/arm-vita-eabi-gcc -march=armv7-a -mtune=cortex-a9 -mthumb -mfpu=neon -mfloat-abi=hard -Wl,-q ...`，无 `--no-warn-mismatch`；`logs/link.stderr.log` 仅命令行、无 warning；`logs/sdk-specs.stdout.log` 中 `no-warn-mismatch` 计数 0。
- `readelf -h -A obj/native/gxm_scene.o`：`Flags: 0x5000000, Version5 EABI`，`Tag_ABI_VFP_args: VFP registers`；最终 `mhgugame-native.elf` 同样 `Tag_ABI_VFP_args: VFP registers`。
- `objdump -dr --no-show-raw-insn obj/native/gxm_scene.o` 调用点（≤40 条内）：`vldr s0/s2...`、`vmov.f32 s1,s0`…`ldr r0,[r6,#0]`、`bl sceGxmSetViewport`，即 r0=context、s0..s5=480,480,272,272,0.5,0.5。
- `/usr/local/vitasdk/arm-vita-eabi/include/psp2/gxm.h:1693` 原文：`void sceGxmSetViewport(SceGxmContext *context, float xOffset, float xScale, float yOffset, float yScale, float zOffset, float zScale);`；`:1747` `void sceGxmDepthStencilSurfaceSetBackgroundDepth(SceGxmDepthStencilSurface *surface, float backgroundDepth);`（头文件无 `__attribute__((pcs(...)))`）。
- SDK 权威本机事实：`strings /usr/local/vitasdk/bin/arm-vita-eabi-gcc` 含 configure 原文 `--target=arm-vita-eabi ... --with-arch=armv7-a --with-tune=cortex-a9 --with-fpu=neon --with-float=hard --with-mode=thumb --with-newlib --disable-multilib ... -meabi=5`；`crt0.o`、`libc.a(accept.o)`、`libm.a(lib_a-acoshl.o)` 均 `Tag_ABI_VFP_args: VFP registers`。
- 独立闭环：`/usr/local/vitasdk/arm-vita-eabi/lib/libvitaGL.a(gxm.o)` 属性 `Tag_ABI_VFP_args: VFP registers`，其 `R_ARM_THM_CALL sceGxmSetViewport` 前为 `vldr s5,[r0]/vldr s0,[r3]/vldr s4,[r1]/ldr.w r0,.../vldr s1,[r2]`——SDK 发布的调用方同样 hardfp。
- `libSceGxm_stub.a(SceGxm_SceGxm_sceGxmSetViewport.o)` 属性只有 `Tag_CPU_name:"7A"`、`Tag_CPU_arch:v7`、`Tag_ARM_ISA_use`、`Tag_THUMB_ISA_use`，**无** `Tag_ABI_VFP_args`；故 ELF 可链接不证明固件边界相符。
- 项目自身 preflight `gen_game.py:1236-1245` 校验归档 `ELF32=v7=VFP=414`（link-report `checks.abi` 414/414/414），但只查 `libmhgugame.a`，不查 GXM stub。
- 最小复核命令（未执行）：`/usr/local/vitasdk/bin/arm-vita-eabi-gcc -Q --help=target | grep -E 'mfloat-abi|mfpu|mthumb'`；`readelf -A .../obj/native/gxm_scene.o | grep Tag_ABI_VFP_args`。

## Open questions
none（固件 ABI 正式文档不在本机属证据边界，非待决策项）。
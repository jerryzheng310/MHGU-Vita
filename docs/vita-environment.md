# PSV 本机调用环境：VitaSDK、原生 GXM 与音频边界

目标以[要求](requirements.md)为准：资源 `ux0:/data/mhxx/data`、VPK只含程序／程序组件，程序与纯资源ZIP分开；第一版须有原版 CG、菜单、选档、建角、进村及配套音频同步。本页只记录用户指定环境，不是外部项目调研。

## 1. 唯一指定的项目调用环境

**实际存在并已只读查看：`/root/test/WineVita/biko3-vita`。**

先前提供的 `/root/test/biko3` 和 `/teat/WineVita/biko3-vita` 在当前会话不存在；不能把它们写成已读取。读取仅限这个同名工程的构建、GPU／shader 调用，不读取 WineVita 父目录下的其他参考工程、备份或游戏数据。

其他项目排除出当前实现参考路线。历史只读材料不删；`references/repacks/3ds_pack/` 是用户原始游戏输入，不属于其他项目参考。不得复制 biko3 的菜单／玩法替代 MHXX 原流程。

## 2. 本机 VitaSDK 部署事实

| 项 | 实际观察 |
| --- | --- |
| SDK 根目录 | `/usr/local/vitasdk` 存在 |
| 当前 shell | `VITASDK` 未设置，PATH 未命中 SDK 工具；不等于 SDK 未部署 |
| 程序工具 | SDK `bin/` 有 `arm-vita-eabi-gcc`、`vita-elf-create`、`vita-make-fself`、`vita-mksfoex`、`vita-pack-vpk` |
| GPU 头 | `arm-vita-eabi/include/psp2/gxm.h` 存在 |
| 已有库 | GXM stub、VitaGL、vitaShark、vita2d 等存在；**存在不等于选择或调用验证** |

此前 ARM 构建使用明确的 SDK 路径和项目局部匹配 newlib 头覆盖，不修改全局 SDK。主机测试通过 Makefile 的 `GLIBC_HEADERS` 在编译命令内设置 `CPATH`，不得全局带入 ARM 构建。

初始只读观察：[environment-observed-v1.json](evidence/runtime/requirements-gpu-environment-v1/environment-observed-v1.json)。其中旧示例路径不存在是当时事实，不改写该记录。

## 3. biko3-vita 中实际采用的构建方式

以下位置都相对于上面的实际目录，来自源码／构建文件读取，不是本轮运行报告：

| 文件位置 | 实际内容 |
| --- | --- |
| `build.sh:5–6` | 选择 `VITASDK` 并检查 `$VITASDK/bin/arm-vita-eabi-g++`；优先已有环境／本机路径，另有 `/usr/local/vitasdk` 路径 |
| `build.sh:24` | `-DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake"`，Release 构建 |
| `CMakeLists.txt:8–11` | C++17；`include(${VITASDK}/share/vita.cmake)` |
| `CMakeLists.txt:79,83` | `src` include；`-Wl,--defsym=__sce_headroom=0x1000` |
| `CMakeLists.txt:87–88` | `SceDisplay_stub`、`SceGxm_stub`；**该调用路线不链接 VitaGL／vita2d／vitaShark** |
| `CMakeLists.txt:105,107` | `vita_create_self`、`vita_create_vpk` |
| `compile_flags.txt:7` | `-idirafter/usr/local/vitasdk/arm-vita-eabi/include` |

本项目不因此强制把现有 C 运行时改成 C++ 或重写构建系统，只复用已明确的本机 SDK／原生 GPU 调用方式。

## 4. 原生 GXM／着色器调用事实

`src/render/gxm.cpp` 中的关键调用：

- `:2242`：`sceGxmInitialize(&params)`；邻近实际配置 `displayQueueMaxPendingCount=1`、`SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE`。
- `:2269`：`sceGxmCreateContext`；`:2278/2282`：`sceGxmCreateRenderTarget`，目标尺寸 960×544。
- `:1880`：`sceGxmShaderPatcherCreate`。
- `:1892–1894`：`sceGxmShaderPatcherRegisterProgram`；`:1916`：`sceGxmShaderPatcherCreateVertexProgram`；`:1060/1071`：`sceGxmShaderPatcherCreateFragmentProgram`。
- `:2356–2357`：`sceGxmSetVertexProgram`／`sceGxmSetFragmentProgram`；`:2364`：`sceGxmSetUniformDataF`。

着色器资料：

- `tools/assets/shaders/` 有 Vita Cg `.cg` 源及 `.gxp` 程序，例如 `skin_v`、`skin_lit_v`、`texture_lit_v`、`texture_lit_f`、`texture_lit_cutout_f`。
- `src/render/gxp_shaders.h:9` 的 `kTextureVertexGxp[]` 是预编译 program 字节数组，`gxm.cpp:1883` 转为 `SceGxmProgram*`，再注册和绑定；不是运行时编译 GLSL。
- **离线编译工具已核实**：`tools/assets/compile_gxp.py:1–8` 明确使用 **SceShaccCg 3.0**，通过项目外 `toolchains/open-shacccg/tools/oracle` 的 ARM 执行工具调用 `libshacccg.elf`，Cg→GXP 输出由该脚本写出。`tools/README.md:65–78` 有实际命令；正常 `build.sh` 只校验现成 GXP，不运行离线编译器。
- 工具链默认位置为 **`/root/test/WineVita/toolchains`**（可由 `BIKO3_GXP_TOOLCHAIN` 覆盖）。本轮实查 `libshacccg.elf`、`shacc-imports.json`、`shacc-traps.json`、`open-shacccg/tools/oracle/unicorn_oracle.py` 和 `venv/bin/python` 均存在；未执行或修改它们。
- **用户已明确决定：本项目重新编写 shader，不复用 biko3 的 `.cg`、GXP 或内嵌程序数组，只参考调用方式。** 因此不把其 shader 来源或复制许可作为当前实现任务；也不再引入其他 shader 项目路线。
- **用户已允许沿用 `/root/test/WineVita/toolchains`，仅作为离线构建工具。** 使用该环境编译本项目新写的 shader；编译器模块、ARM 执行工具与 Python 环境均不进入 VPK，不作为设备运行依赖。
- 所读链接及 GPU 调用中没有运行时 shadercache／libshacccg 依赖证据；不能把注释里的工具名称当实际链接。该结论仅限已读位置，不是整个系统审计。

离线工具链文件实查：[toolchain-observed-v1.json](evidence/runtime/shader-environment-confirmation-v1/toolchain-observed-v1.json)。这份记录证明文件部署与脚本配置，不宣称编译执行通过。

## 5. 本项目 GPU 与音频分工

1. 使用原生 PSV GPU 管线承接原版 PICA 状态／着色行为。顶点／像素处理、纹理采样、栅格化、深度／混合、缩放与合成由 GPU 负责，不以 CPU 软件渲染代替。
2. CPU 执行原版逻辑、兼容服务、I/O／准备和 GPU 提交；不复制参考工程的菜单、角色或场景冒充 MHXX。
3. 第一版音频包含原版 CG 音画同步、菜单／村庄 BGM 与必要音效，暂停／跳过／切场景统一处理时间轴和缓冲。
4. **本轮没有确认 biko3 的音频实现或同步方案，也没有接通本项目音频。** GPU 环境记录不能当作音频工作已完成。后续只读取本机 SDK 所需音频接口及该指定工程的相关调用，不另找项目扩大路线。
5. GPU 库存在、shader 程序可读取或交叉构建成功都不是游戏场景验收。没有运行此参考工程、部署设备、安装依赖、修改环境／服务或重编译其 shader。

## 6. 当前启动加载器的资源布局

默认配置和Vita入口统一为 `ux0:/data/mhxx/data`，无旧根回退。实际读取：

```text
ux0:/data/mhxx/data/code.decompressed.bin   12,996,608 B
ux0:/data/mhxx/data/exheader.bin                 1,024 B
ux0:/data/mhxx/data/static.crs                  49,152 B
ux0:/data/mhxx/data/romfs/...           仅复制约定，当前未挂载使用
```

资源目录在 `build/vita-deploy/arbiter-caller-data-root-v1/data/mhxx/data/`。完整RomFS13762文件（含隐藏.crr）保留原结构，根static.crs另复制供启动loader读取。新完整／快速纯资源ZIP都不含VPK；程序单独给，见[复制说明](vita-smoke-test.md)。源→副本SHA、ZIP CRC通过，不是本轮IVFC／guest／设备验收，原件和旧包不动。

日志／状态保持父目录 `ux0:data/mhxx/runtime.log`、`ux0:data/mhxx/runtime_state.json`；复制资源只合并子目录，不删除mhxx父目录。

新程序 `build/psv-runtime/data-root-arm-parent-v1/mhxx-runtime.vpk`（96366B），仅eboot.bin／sce_sys/param.sfo，无游戏资源。父核ELF新根存在／旧根不存在、日志路径不变；核心675／caller736／wrapper388／服务514／前缀138／ARM34均零失败。生成路径仍停0x12AAE4，JSON5313B含NUL余830B，已有用户回传同源实机底座日志到12AAE4；无五场景／音频验收。原生成链仍297；新增kernel provenance／原子8B回包map API后3610／0、TLS及全旧回归／ARM34／0，API尚无生产调用者，未接端口／SM；type20非linear分配，部分fine仅mainTLS，BSS/STACK已有word epoch及known整字内byte写，未知词部分知识仍拒；guest FPSCR只原03000000写入且不碰Vita FP；未做新original/device。内部包不替换此已测底座，不请用户重复测试。资源布局／SDK未变，完整新源证据见[状态](implementation-status.md#6-面向菜单集成的内部工作)。

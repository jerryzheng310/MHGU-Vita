## Result
`-fshort-enums` 只改变 enum 类型本身的宽度；v57 这条 GXM/Display 路径的 SDK 关键 struct 全部由固定宽度整型/指针构成，没有任何 enum 字段，short 与 GCC 默认 ABI 下 offset/sizeof 相同。该 flag 不是黑屏根因，明确排除此候选。

## Evidence
- 工具链：`tools/vita/gen_game.py:118-120` GEN_CFLAGS 含 `-fshort-enums`；`build/vita-aot-game/switch-1.4-v124/compile-report.json` 中 **414/414** 个 TU 的 argv 都含它；index 386 `native_gxm.c`、390 `gxm_scene.c` 均 `state=ok`、`compilerRc=0`，生成的 C 也一样。
- 逐字段（`psp2/gxm.h`；全头无任何 enum 类型成员）：
  - `:1386-1394 SceGxmRenderTargetParams`：`uint32 flags; uint16 width/height/scenesPerFrame/multisampleMode; uint32 multisampleLocations; SceUID(int)`。offset 0,4,6,8,10,12,16 → **0x14**。
  - `:1229-1241 SceGxmContextParams`：5 组指针+`SceSize`，最后 `unsigned int`；offset 0..40 → **0x2C**。
  - `:1110-1116 SceGxmVertexAttribute`：`uint16 streamIndex/offset; uint8 format/componentCount; uint16 regIndex`；offset 0,2,4,5,6 → **8**。`format` 是 uint8_t，不是 enum。
  - `:1119-1122 SceGxmVertexStream`：`uint16 stride/indexSource`；`indexSource` 是 uint16_t → **4**。
  - `:1095-1103 SceGxmBlendInfo`：`uint8_t colorMask` + 6 个 `uint8_t:4` 位域 → **4**；位域声明类型不是 enum。
  - `psp2common/display.h:56-63 SceDisplayFrameBuf`：`SceSize`(=unsigned int, `psp2common/types.h:56`), `void*`, `unsigned pitch/pixelformat/width/height`；`pixelformat` 是 unsigned int 不是 enum → **0x18**，offset 0,4,8,12,16,20。
  - 另 `SceGxmInitializeParams :60-66`、`ShaderPatcherParams :1361-1379`、`ColorSurface :1191-1196`、`DepthStencilSurface :1199-1205` 也全是 unsigned/SceSize/指针/`SceGxmTexture`。
- 实参：`gxm_scene.c:3214-3220`（rt）、`:2676-2684`（fb）、`:3104-3111`（blend）、`:3069-3078`（attrs）；`native_gxm.c:267-277`（ContextParams）。全部只写上述固定宽度字段。
- 唯一真实 ABI 差异是 enum 形参 4→1 字节（如 `gxm.h:888-895` TextureFilter、`:998-1006` ScaleMode/OutputRegisterSize）；AAPCS 调用时扩到 32 位。`debug/aot.log` 有 **322 条 frame（最后 19260）**、**49 条 rc=0x0**、**0 条非零 rc**、**0 条 “set frame buffer rc”**；46 张纹理的 InitSwizzled/SetMinFilter/SetMagFilter/SetUAddrMode/SetVAddrMode 全成功，说明 enum 实参被固件接受。链接使用 `libSceGxm_stub.a`（`gen_game.py:265-268`），不是 `_weak` 空实现。
- `build_utils.h` 的 `VITASDK_BUILD_ASSERT_EQ` 只在定义 `ENABLE_VITASDK_BUILD_ASSERT` 时生效，本 build 未定义；结论来自真实字段声明、实际 argv 和设备日志，不依赖被关闭的断言。
- 内部跨 TU 的 `NgxConfig.attrs[3]` 确实会从 12B 变为 3B（数组步长），但 414/414 TU 同 flag，`gxm_scene.c` 与 `native_gxm.c` 两侧一致；SDK 边界无此结构。

## Root cause
0 条属于 `-fshort-enums`。两个候选通道均排除：(a) SDK struct 布局无 enum 字段；(b) enum 形参宽度有 AAPCS 扩宽，且日志显示相关调用全成功。黑屏若仍存在，应在颜色面内容/显示提交路径另查，不属本候选。

## Open questions
none
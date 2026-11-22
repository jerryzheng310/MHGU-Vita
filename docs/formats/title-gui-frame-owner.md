# 标题 GUI 帧队列归属（title_gui_present）

以下是 MHGU 1.4.0 Switch `main` 的 guest 地址（NSO raw + `0x200000`）。本文件记录一个**尚未安装**的
frame-owner 队列模块：它只把已经证过的原版 GUI Texture 2D 消费回执映射成 `title_frame_draw_gui_2d`
调用，不注册任何钩子、不创建帧/显示写者、不做任何 present。模块存在不改变生产行为；下述内容都是静态源码
接缝，不表示设备画面已发布。

状态、API 与逐条判据也写在 `src/aot/include/title_gui_present.h` 与 `src/aot/hle/title_gui_present.c`
的头注释里；本文件是两者的来源说明与未证边界。

## 原帧内顺序（同一次 `0xdbe66c` 调用）

一次原版 title 帧的 owner 是 `0xdc0874`（frame record begin，`0xdbe66c` 由它内部的 `0xdc0a74` 调用）。
在该次 `0xdbe66c` 内部：

1. `0xdbe714 → 0xdbe9c8`：先消费原排序队列里的 GUI 命令（`renderer+0x33f4c` XOR `renderer+0x1f` 选槽，
   `renderer+0x43bb10+slot*4` / `+0x43bb18+slot*4` 取队列首/项数），`0xdc0294` 从排序项 `+4` 取命令，
   kind 0 走 `0xdc0420 → 0xdbee2c → 0xdc014c`，最终 `blx r7` 才是
   `nvnCommandBufferDrawArrays`（LR `0xdc0150`）。GUI 消费发生在 present **之前**。
2. `0xdbe7dc → 0xdc0524`：present 调度。`0xdc0524` 内 `0xdc0574..0xdc0584` 先读
   `[renderer+0x3baf9]`，非零就跳到 `0xdc05d0`，整段 present 被跳过；为零才在 `0xdc0588..0xdc05cc`
   走到 `0xdc05cc bl 0xa6a30c`（原版 `nvnQueuePresentTexture(queue=[owner+0x46f8],
   window=owner+0x4740, index=[owner+0x46fc])`）。
3. `0xdc0874` 末尾 `0xdc0bdc b 0xa6a28c`：present 之后才 acquire 下一帧的 window texture
   （`0xa6a28c`，`sync=owner+0x4700`、`window=owner+0x4740`、`out=owner+0x46fc`）。

也就是说，同一个原帧内：**GUI 消费先（`0xdbe714`/`0xdbe9c8`），present 后（`0xdbe7dc → 0xdc0524 →
0xdc05cc`），acquire 最后（`0xdc0bdc → 0xa6a28c`）**。本模块的调用方（未来的 installer + 原生
frame 调用者）必须在这个顺序下工作：issue 只会在 `0xdbe9c8` 的同步借用期到达，
`title_frame_begin` 由调用方更早开始，`title_frame_end` 在 present 之后、下一次 acquire 之前结束，
随后调用一次 `title_gui_present_frame_done`/`drop`。

证据：`build/native-title-v243/evidence/title-gui-frame-order-parent-verify-v1/stdout.bin`
（`0xdbe710..0xdbe7f0`、`0xdc0a68..0xdc0a80`、`0xdc0bd0..0xdc0be0`），
`title-runtime-begin-end-binding/stdout.bin`（`0xdc0874..0xdc0be0`：`0xdc0a74 bl 0xdbe66c`、
`0xdc0bdc b 0xa6a28c`），`title-frame-owner-original-v1/stdout.bin`（`0xa6a28c`、`0xa6a30c`、
`0xdc0524`、`0xdbe66c` 的窗口与 `0xdc05cc` 的直接调用者）。

## 每帧时序与线程前提

调用方（未来接线时）必须按顺序：

1. `title_frame_begin()`（本模块从不调用 `title_frame_begin/end`，也不碰 `SetFrameBuf`）；
2. 让原帧跑到本模块的 issue sink（`title_gui_present_issue_sink`，由未来 installer 传给
   `title_gui_capture_install`，本任务不注册）；
3. 若 `title_gui_present_pending()`，在**同一线程**调用 `title_gui_present_draw_queued()`，返回值就是
   实际发出的 draw 数；
4. `title_frame_end()`（present 仍由 `title_frame` 的既有实现负责，本模块没有第二个显示写者）；
5. 该帧恰好调用一次 `title_gui_present_frame_done(gpu_quiesced)` 或
   `title_gui_present_drop(gpu_quiesced)`。

第一次 issue 打开下一帧。`draw_queued` 不在入队线程 → 整帧 drop（一条都不画）；`draw_queued` 之后未被
发出的队列条目在 `frame_done` 时丢弃，绝不带到下一帧。队列上限 64 条 accepted draw；溢出即标记本帧
degraded 并 drop 全部（不画半帧）。

## 逐条接受判据（全部满足才入队一条 draw）

1. `title_gui_capture_texture2d(issue,&tex)` 为真，且 `issue->state.valid && recording &&
   !recording_failed`。不是同一个同步借用的 `TitleGuiIssue`、不是四个已审 variant 都拒绝。
2. RT：`rt.valid && rt.n==1 && rt.direct_texture_match==1 && state.window.valid &&
   rt.color.valid`，且 color 宽高非零。
3. viewport：`fixed.viewport_valid` 且 `x==0 && y==0 && w==rt.color.width && h==rt.color.height`。
4. scissor：`fixed.scissor_valid` 且同样等于整张 RT → 传 `clip = NULL`。**任何其它 scissor 一律拒绝**
   （不近似、不放宽为全屏；GXM region clip 是 tile 粒度，本来也表达不了任意像素 scissor）。
5. ColorState：`color_valid && color_logic_op==3 && color_alpha_test==8`；`color_blend_enable` bit0
   决定 OPAQUE(0)/SRC_ALPHA(1)。两种都要求 `channel_mask_valid && (channel_mask&0xF)==0xF`。
   SRC_ALPHA 还要求 `blend_valid && srcC==5 && dstC==6 && srcA==2 && dstA==6 && eqC==1 &&
   eqA==1 && advanced==0`；其它 blend 预设不映射。
6. DepthStencil：`depth_stencil_valid && ds[1]==0 && ds[3]==0 && (ds[0]==0 || (ds[0]==1 &&
   ds[2]==0))`。Polygon：`polygon_valid && poly[0]==0 && poly[2]==1 && poly[3]==0`。原始字节，不做
   额外 enum 解码。
7. Sampler：`source.sampler.valid`；min filter word 接受 0..5、mag filter word 接受 0..1（其它值一律
   拒绝），wrap 三个 word 只接受 1（REPEAT）、0 或 7（CLAMP_TO_EDGE），`lod_bias==0`、`max_aniso<=1`、
   `compare_mode==0`。映射按参考实现自己的语义
   （`references/MHGURecomp/runtime/nvn/vulkan/textures.c:912-917` 的 `create_sampler`）：mag==1 → LINEAR，
   否则 NEAREST；min∈{1,3,5} → LINEAR，否则 NEAREST；min∈{4,5} → mip 开启，否则关闭。GXM 没有独立的
   min/mip 细分（只有一个 mip 开关位），所以参考的 mipmapMode 收敛为
   `SCE_GXM_TEXTURE_MIP_FILTER_ENABLED/DISABLED`；这是按参考 Vulkan 语义对齐，不是 GXM 等价性证明。
   四组原版 preset（`title-gui-original-sampler-presets-v2`：WrapLinear/ClampLinear = min 5 / mag 1，
   WrapPoint/ClampPoint = min 2 / mag 0，wrap 1 或 7）全部通过这条判据；其它 filter/wrap/compare/aniso/
   bias 一律拒绝。
8. 纹理：`title_texture_binding_resolve_low(low=&tex.source.low_record,…)` 必须 found 且唯一；随后用
   `mhgu_aot_read` 复核当前 guest 态 `[rtexture]==0x19936dc`、`[rtexture+0xd0]==low`、
   `[low]==0x19914a8`；再 `title_texture_binding_acquire(rtexture,low,&lease,&texture)`。BUSY 表示
   本帧已持有同一 entry → 复用已存 lease/descriptor，不重复 acquire；其它非 OK 一律拒绝。
9. 顶点：`tex.source.vertices` 四个 24B（xyz 3 float LE；`offset12` 的 u8[4] 按已证 `0x25`
   R8G8B8A8_UNORM 小端低到高为 R,G,B,A，各 /255；`offset16` 两个 float 为 uv），全部必须有限。
   primitive 是 NVN quad 拓扑白名单：`5`（TRIANGLE_STRIP）→ `TITLE_FRAME_GUI_STRIP`，
   `6`（TRIANGLE_FAN；4 顶点 fan 与索引 {0,1,2,3} 语义一致）→ `TITLE_FRAME_GUI_FAN`，
   `7`（QUADS；4 顶点 quad list 与 4 顶点 fan 的三角形集合完全相同）→ `TITLE_FRAME_GUI_FAN`；
   其余 mode 一律拒绝。原 topology LUT 在 `0xdbeab0..0xdbeb18` 建立、由 binding record 的 word0
   bits 21..28 索引（`0xdc0134/0xdc0138`，`0xdbee4c/0xdbee50` 同构），`0xdbea14 mov r7,#1` 给出 index 1
   的值，因此 LUT 已证值集是 `{0,1,3,4,5,10,11,12,13,7}`；其中能由 4 顶点 first=0 画出 quad 的是 5/7，
   6 是 NVN 枚举里的 TRIANGLE_FAN，三者一起作为白名单（实际运行 mode 值尚未由设备日志证实）。
10. 线程/队列：记录入队线程；`draw_queued` 必须在同一线程，否则整帧 drop。队列上限 64；溢出即
    degraded 并 drop 全部（不画半帧）。

uniform 直接用 `tex` 的 matrix/world/proj/inv_size/uv_rect/scale/ambient 与 `uv_mode` 填
`TitleFrameGui2DUniforms`，不做任何 CPU 端变换或 Y 翻转（`title_frame` 的 GXP 只翻一次）。除
`title_frame_draw_gui_2d` 与五个 texture sampler setter（min/mag/mip/U/V）外，本模块不发任何 GXM
调用。

## 拒绝语义

- 单条 quad 不满足 1..10 中任何一条 → **只跳过该 draw**，`title_gui_present_last_error()` 给出可读原因，
  每个原因有自己的计数器；同一帧其它合格的 quad 仍可被画出。
- 队列溢出（>64 条 accepted）或 issue/draw_queued 跨线程 → 整帧 degraded 并 drop 全部，不画半帧。
- `title_frame_draw_gui_2d` 返回非 OK → 该次绘制所在的 scene 已由 `title_frame` 关闭，停止后续 draw；已画出的不回退。
- 已接受但未被发出的条目在 `frame_done` 丢弃，绝不重放到下一帧。
- `frame_done`/`drop` 对每个 lease **恰好释放一次**，随后 `title_texture_binding_collect`；重复调用不会
  二次释放。

## sampler 写在租借描述符上的前提

第 7 条映射出的 min/mag/U/V 只在**绘制前**写到 `title_texture_binding_acquire` 返回的
`SceGxmTexture` 上（`sceGxmTextureSetMinFilter/SetMagFilter/SetMipFilter/SetUAddrMode/SetVAddrMode`）。
这之所以合法，
只因为 binding 的契约是**每个 texture entry 每 native 帧最多一个 lease**，且本模块由单一 frame-owner
线程调用：它同一时刻对同一 entry 只持有一个 lease，其它帧/线程看不到这个 descriptor，每次写入都紧接在
消费它的 draw 之前。任何第二个持有者、第二个线程或跨帧 lease 都让这个前提失效，此时 descriptor 必须按
const 处理，本模块不得使用。

## 仍未证 / 不覆盖的事项

- **无 installer**：本模块没有注册 hook、没有调用 `title_gui_capture_install`，也没有任何生产调用者。
- **无实机**：没有设备、视觉或原流程验收；不声称接线完成、画面发布、present 成功或设备接受。
- **非整屏 scissor 不支持**：只有等于整张 RT 的 scissor 才接受，其它一律拒绝，不近似。
- **glyph/font、Polygon/Blend/Dev/3D、movie 路径都不覆盖**；只覆盖四个已审 GUI Texture 2D variant 的
  单 quad（first=0、count=4）。
- **present 被跳过时本模块不发布**：原版 `0xdc0524` 在 `[renderer+0x3baf9]!=0` 时跳过 present
  （`0xdc0574..0xdc0584`）。本模块不读这个字节、不据此present，也没有任何发布动作；这种帧只是不会在本
  模块里被画出来，绝不把“未 present 的帧”当成已发布。
- GXM 没有独立的 min/mip 细分：参考的 minFilter/mipmapMode 只能分别落到 GXM 的 min filter 与单一 mip
  开关位（`SCE_GXM_TEXTURE_MIP_FILTER_ENABLED/DISABLED`），这是按参考 Vulkan 语义
  （`references/MHGURecomp/runtime/nvn/vulkan/textures.c:912-917`）映射，不是 GXM 等价性证明；wrap 的 0
  与 7 都按 CLAMP_TO_EDGE 处理（与参考的 `case 0: case 7:` 一致），未在设备上区分。
- 原 topology LUT 的 index 1 值由 `0xdbea14 mov r7,#1` 静态确定；每个 GUI binding record 的 word0
  bits 21..28 实际取值未在本层读取，设备日志也未证实实际运行的 mode 值，因此 5/6/7 是三元素白名单
  （都能由 4 顶点 first=0 表达为 quad），不是“已观测到本次 GUI 就是这个值”。

本模块不改变 `src/aot/runtime/boot.c`、`title_movie_present.*`、`title_frame.*`、`nvn.c`、
`title_gui_capture.*`、`title_texture_binding.*` 的任何行为，也不注册第二个显示写者。

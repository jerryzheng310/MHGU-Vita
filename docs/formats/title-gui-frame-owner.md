# 标题 GUI 帧队列归属（title_gui_present）

以下是 MHGU 1.4.0 Switch `main` 的 guest 地址（NSO raw + `0x200000`）。本文件记录一个 frame-owner
队列模块：它把已经证过的原版 GUI Texture 2D 消费回执映射成 `title_frame_draw_gui_2d` 调用。B2 已把它
接进原帧边界（`boot.c` 安装观察器，`title_movie_present.c` 是唯一帧写者），但本模块自己仍然不创建帧、
不调用 `title_frame_begin/end`、不碰 `SetFrameBuf`、不做任何 present。下述内容都是静态源码接缝与接线路
径，**仍无实机证据，未验像素**，不表示设备画面已发布。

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

## 冷启动初始化顺序（prepare 步骤）

第 8 条的 `title_texture_binding_acquire()` 要求 GXM 已初始化（`ngx_query` 的
`global_init_owned`），而本模块不拥有 GXM。冷启动首帧若两者顺序颠倒就会死锁：GUI 的第一条
issue 在 lease 处被拒 → GUI 队列空 → `tmp_present_after_original()` 在无 movie pending 时提前
返回 → 唯一会调 `title_frame_init()` 的点永远走不到 → GXM 永不初始化。修法是把「准备帧后端」
做成 issue 侧的一个显式步骤，owner 仍是唯一帧写者：

1. `title_movie_present_install()` 成功后调用
   `title_gui_present_set_frame_prepare(title_movie_present_prepare_frame)`（`boot.c` 先 install movie
   present、后 `title_gui_capture_install`，所以第一条 issue 到达前 owner 一定已注册）。
2. `tgp_open_frame()` 在一帧的第一条 issue 打开该帧时调用该回调一次，位置在**任何 lease 之前**；
   返回 false 或回调为 `NULL` 都让该帧**不打开**：不入队、不 lease、按
   `TGP_REFUSE_FRAME_PREPARE` 独立计数并限频 LOG，`title_gui_present_pending()` 也不会为真
   （诚实 fail-closed，不回退、不放宽）。
3. `title_movie_present_prepare_frame()` 在 `g_tmp_lock` 下走一次性 `tmp_prepare_frame_locked()` →
   `tmp_title_frame_start()` → `title_frame_init()`（已 ready 直接 true；已 blocked 或一次性尝试已用掉则 false，**不重试**），
   **不分配 staging、不 begin/end、不碰 scanout**，失败原因进 `tmp_frame_failf` 的 LOG（真实
   `title_frame` status/native rc）。因此 boot 期仍不初始化 GXM，显示写者也仍只有一个。
4. per-frame prepared 标志随 `tgp_reset_frame()` 清零，下一帧再问一次；owner 自己不重试。

## staging 与帧初始化解耦

`tmp_staging_alloc()` 不再嵌在 `!g_tmp_frame_ready` 块里，否则 GUI 先完成帧初始化后，首个 movie 帧
会跳过分配，`tmp_stage_copy_locked()` 因 staging 未映射而拒绝，`movie00` 永不显示。现在两者各有
自己的一次性标志：`g_tmp_frame_attempted`（`title_frame`/GXM）与 `g_tmp_staging_attempted`（YUV
staging CDRAM）。`tmp_present_after_original()` 先确保帧后端 ready（owner 1），再在
`movie_pending && g_tmp_staging == NULL` 时尝试分配一次（owner 2，`tmp_staging_alloc()` 已分配时
直接返回 true）；失败沿用既有 blocked/drop 语义（`g_tmp_present_blocked = true`、丢 pending、
`title_gui_present_drop(false)`）。**纯 GUI 帧绝不分配 staging**，movie 先到时行为与旧版一致。

## 每帧时序与线程前提

唯一帧写者 `title_movie_present.c` 的 `tmp_present_after_original()` 必须按顺序（帧后端的
`title_frame_init` 已由上面第 1..3 步在首条 issue 或首个 movie pending 处完成，本序列不再启动
GXM，只做 pending 判定、staging、begin/draw/end）：

1. `title_frame_begin()`（本模块从不调用 `title_frame_begin/end`，也不碰 `SetFrameBuf`）；
2. 若 `title_gui_present_pending()`，在**同一线程**调用 `title_gui_present_draw_queued()`，返回值就是
   实际发出的 draw 数；`title_gui_present_draw_failed()` 为真时该 scene 已被 `title_frame` 关闭，
   不得再发 movie draw、也不得再调 `title_frame_end`；
3. 若该帧还有 movie pending，再 `title_frame_draw_yuv(...)`（GUI 先、movie 后）；
4. `title_frame_end()`（present 仍由 `title_frame` 的既有实现负责，本模块没有第二个显示写者）；
5. 该帧恰好调用一次 `title_gui_present_frame_done(gpu_quiesced)` 或
   `title_gui_present_drop(gpu_quiesced)`：end 成功 → `true`；begin/end/任一 draw 失败 → `false`
   （不得把 lease 当成已 quiesce）。
6. 同一帧同时出现 GUI 与 movie 属于预期外：记一条限频 LOG 后仍按上述顺序画。

第一次 issue 打开下一帧（打开前先跑上面第 2 步的 prepare，被拒就不打开该帧）。`draw_queued`
不在入队线程 → 整帧 drop（一条都不画）；`draw_queued` 之后未被
发出的队列条目在 `frame_done` 时丢弃，绝不带到下一帧。队列上限 64 条 accepted draw；溢出即标记本帧
degraded 并 drop 全部（不画半帧）。

## 帧身份（`queue_begin`）与陈旧队列

`TitleGuiIssue.queue_begin` 是原一帧排序队列的基址，本模块用它做帧身份：

- 一帧的第一条 issue 记录 `queue_begin`。同一帧内它必须一致。
- 若已存在**未绘制**（accepted 但还没 `draw_queued`）的队列，而新 issue 的 `queue_begin` 不同（例如原
  present 被 `[renderer+0x3baf9]!=0` 跳过，或该帧根本没走到 present），先整帧 drop：每个 lease **恰好
  释放一次**并 `title_texture_binding_collect`；因为这一帧从未提交任何 GPU 工作，`gpu_quiesced` 传
  `true` 是诚实的，随后用新的 `queue_begin` 开新帧，并记原因与计数。
- 若本帧队列已经发出去（`draw_queued` 已跑）但 `frame_done` 还没到，新 `queue_begin` 只**拒该 issue**：
  旧 lease 可能仍被已提交的 GPU 工作引用，不能提前释放，也不开第二帧。
- `draw_queued` 之后、`frame_done` 之前到达的同帧 issue 一律拒绝（原因可见、计数）。
- `frame_done`/`drop` 清空帧身份；下一次 issue 重新记录。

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
- `queue_begin` 变化时：未绘制的整帧被 drop（`gpu_quiesced=true`，从未提交 GPU 工作）；已绘制未
  `frame_done` 的帧只拒新 issue（旧 lease 不提前释放）。两者都有可读原因与独立计数。
- 一帧打开时的 frame prepare owner 被拒或未注册 → **整帧不打开**（`TGP_REFUSE_FRAME_PREPARE`，独立
  计数 + 限频 LOG）：不入队、不 lease、`title_gui_present_pending()` 为假。owner 自己不重试。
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

- **安装是 fail-closed 的**：`boot.c` 在 `title_movie_present_install` 之后调用
  `title_gui_capture_install(NULL, title_gui_present_issue_sink, NULL)`；安装失败只 LOG NOTREADY，
  不 abort、不伪造成功，原启动与既有步骤顺序不变。安装成功也不代表本模块已经画过任何一帧。
- **无实机证据、未验像素**：没有设备、视觉或原流程验收；不声称画面发布、present 成功或设备接受。
- **纯 GUI 帧不分配 staging**：`title_frame_init` 懒执行且只执行一次，入口是首条 GUI issue 的
  prepare 步骤（`title_movie_present_prepare_frame`）或无 GUI issue 时的 movie pending；movie YUV
  staging CDRAM 块是**独立的一次性分配**，只在该帧真的有 movie snapshot 时进行，纯 GUI 帧不付这份
  CDRAM，GUI 先初始化帧也不影响后续首个 movie 帧拿到自己的分配。两者各自失败即 blocked，都不重试。
- **GXP 首次 enable 的失败语义**：GUI 首次需要时只调一次
  `title_frame_enable_gui_2d(title_gui_2d_v_gxp, title_gui_2d_f_gxp)`；失败即进入 blocked（不重试、
  不发布），已取得的 `title_frame`/GXM owner 全部保留，原因写入 `title_frame_last_error()` 并 LOG。
- **GUI 帧在本单元的其它不发布路径**：`g_tmp_present_blocked`/`g_tmp_gpu_busy` 时、`title_frame_init`
  或 staging 分配失败时、`title_frame_enable_gui_2d` 失败时，GUI 队列被 `drop`。`gpu_quiesced` 只在
  能证明没有未完成 GPU 工作时才为 true（blocked/busy 路径用 `g_tmp_gpu_dirty`，未 begin 的失败路径
  与 begin/end/draw 失败路径保守传 false，只保留不回收）；`title_frame_begin`/`end`/movie draw 失败后
  整单元 fail-closed，保留 owner。若 GUI 队列 pending 但 `draw_queued` 一条都没发出（例如所有 sampler
  setter 都被 GXM 拒），`title_frame_end` 会因“0 draw”拒绝该帧，同样进入 fail-closed。
- **非整屏 scissor 不支持**：只有等于整张 RT 的 scissor 才接受，其它一律拒绝，不近似。
- **glyph/font、Polygon/Blend/Dev/3D、movie 路径都不覆盖**；只覆盖四个已审 GUI Texture 2D variant 的
  单 quad（first=0、count=4）。
- **present 被跳过时本模块不发布**：原版 `0xdc0524` 在 `[renderer+0x3baf9]!=0` 时跳过 present
  （`0xdc0574..0xdc0584`），present wrapper `0xa6a30c` 不会被调用，因此本模块的绘制入口根本不会运行；
  该帧的 GUI 队列保持“未绘制”，在下一次不同 `queue_begin` 的 issue 到来时按帧身份规则整帧 drop
  （`gpu_quiesced=true`）。本模块不读这个字节、不据此 present，也绝不把“未 present 的帧”当成已发布。
- GXM 没有独立的 min/mip 细分：参考的 minFilter/mipmapMode 只能分别落到 GXM 的 min filter 与单一 mip
  开关位（`SCE_GXM_TEXTURE_MIP_FILTER_ENABLED/DISABLED`），这是按参考 Vulkan 语义
  （`references/MHGURecomp/runtime/nvn/vulkan/textures.c:912-917`）映射，不是 GXM 等价性证明；wrap 的 0
  与 7 都按 CLAMP_TO_EDGE 处理（与参考的 `case 0: case 7:` 一致），未在设备上区分。
- 原 topology LUT 的 index 1 值由 `0xdbea14 mov r7,#1` 静态确定；每个 GUI binding record 的 word0
  bits 21..28 实际取值未在本层读取，设备日志也未证实实际运行的 mode 值，因此 5/6/7 是三元素白名单
  （都能由 4 顶点 first=0 表达为 quad），不是“已观测到本次 GUI 就是这个值”。

B2 只改 `src/aot/runtime/boot.c`（安装）、`src/aot/hle/title_movie_present.c`（唯一帧写者的懒初始化
与绘制顺序）、`src/aot/hle/title_gui_present.c`/`.h`（帧身份、`draw_failed`）、`tools/vita/gen_game.py`
（`title_gui_2d_gxp.h` 进 RUNTIME_HEADERS）与本文件；`title_frame.*`、`nvn.c`、`title_gui_capture.*`、
`title_texture_binding.*` 的行为不变，也没有第二个显示写者。

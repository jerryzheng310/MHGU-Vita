# 原版标题 GUI：录制与排序消费

以下是 MHGU 1.4.0 Switch `main` 的 guest 地址（NSO raw + `0x200000`）。这是静态源码接缝，不表示设备已出画。

## 两端观察，不把录制当成出画

- `title_gui_capture.c` 在 `0xc4fe44 → 0xc4feb4` 范围内，只观察 `0xc50234 → 0xb3eff4` 的 4 顶点、first=0 命令。原函数照常执行。`ctx+0x6c` serial 与 `ctx+0x40` 队列计数各增 1 时，读 `[ctx+0x3c] + old_count*8` 的 `{sort_key, command}`。`0xb3f0fc` 写命令指针。命令前 0x1c 字节须匹配 kind 0、serial 低 15 位和 4/0。顺序由原队列消费者决定，不由这些回调决定。
- 只认 `ctx+0x1d8 = 0xd7376b18` 与 `ctx+0x168` 的 selector 1（TGUI 的 Texture 变体）；还需原 rTexture `+0xd0` 与 `ctx+0x2054` 是同一非零 low。原四顶点每项 24B，分别为 `float x,y,z; u32 packed_color; float u,v`，颜色最高字节是 alpha（`0xc4e13c`／`0xc4e148`），其余通道映射不由这一证据决定。
- `gui+0x56 bit 6` 为 0 时调 `0xc4eb9c`，将 `gui+0x10` 的矩阵加 `ctx+0x64` 到矩阵 `+0x38` 再入缓冲；为 1 时调 `0xc3e3b0`，矩阵原样复制。两条都设置 `[draw+0x18bc]`，不是“有/无矩阵”。采集到的是 writer 此刻的内容，不证明排序消费后实际绑定的 uniform；CPU 布局也不能替代 GPU 乘法方向的证据。
- `0xdbe66c` 主分支的 `0xdbe714 → 0xdbe9c8` 消费原排序队列；`renderer+0x33f4c` XOR `renderer+0x1f` 字节选槽，`renderer+0x43bb10+slot*4` 取队列首地址，`+0x43bb18+slot*4` 取 8B 项数。`0xdc0294` 从排序项 `+4` 把命令取入 `r11`，kind 0 走 `0xdc0420 → 0xdbee2c → 0xdc014c`。`0xa685e4` 与消费者绑定同一 `nvnCommandBufferDrawArrays` cell `0x1b1fcd0`；`nvn.c` 只在 LR `0xdc0150` 把原参数和 R11 交给观察器，不改变原计数及返回值。
- `TitleGuiSnapshot` 只代表 recording。`TitleGuiIssue` 只代表符合原 ABI 的实际消费候选，要求原 cmd buffer `[renderer+0x94]` 一致；不是已配对的 GUI、真正 GXM draw 或 present。两端之间没有按指针跨帧猜配对的缓存。后续需在同一原 frame owner 下按消费顺序关联并处理拒绝，不能以录制序列替代排序、掩盖被跳过的 draw 或制造第二个 scanout owner。

## 消费期 Texture 2D 取值（仅四变体）

`title_gui_capture_texture2d()` 只能在 issue sink 同步借用同一个 `TitleGuiIssue` 指针时调用。它先重读并 `memcmp` 该 issue 的命令，再从实际 R11 `command+0xc` 取 record、`record+8` 取 program；live root SPK 锚为 `[0x1a41b88]==0x2326afc`、`[cell]→manager`、`[manager+0x4313c]→root`、`[root+0x90]→meta`。meta+0/+4/+0x24 必须是已重定位的 desc/ID/key 基址；`prog==meta+0x4028+index*0x48`，只接受 3688/2952/2550/4035，并在 `index+1` 的 16B key record 整读验证 lo/hi 与 program index。`prog+8=01000004`，`+0xc=1001/401002/401002/801003`，`+0x44=6/6/6/7`；`prog+4`/`+0x40` 用 live 重定位指针检查 desc/ID 数组，`+0x20/+0x24` 是 live code 指针，不能与文件索引比较。

四变体的 8B desc 与 u32 ID 数组按证据逐项核对；最后一个 texture-group desc（`0x50100`/`0x60140`）只核对，不作为 UBO 读取。每个所用 desc 的 `idx=(w0>>6)&1023` 必须小于 `prog+0x44`；`record+0xc+4*idx` 取地址、清低 4 位，`w0>>16` 为长度，按需要前缀读取：`CBGUIMatrix` 64B、`CBGUIGlobal` 前 16B、`CBViewProjection` 的 +0x118/+0x11c/+0x128/+0x12c（读 0x130 前缀）、`CBGUICoord` 前 24B、`CBGUIColor` 前 16B scale + 后 16B ambient（无颜色变体固定 unity/zero）。输出前 `isfinite` 全查，`inv_size>0`，wrap 的 `hi-lo>0` 且有限，P 分母 `P[0x12c]-M[14]*P[0x11c]` 有限非零；basic 不额外要求 rect 范围。

未知 key、非四变体、root SPK 未就绪/未重定位、字体或其他原路径、以及任何非同步 issue 指针一律返回 false，且不写输出、不写 guest。该结果是同一 GXM frame owner 下一步可用的 CPU 值拷贝，不表示 live NVN shader bind、GXM draw 或设备出画已核对；超出四证据变体不要调用。

证据：`build/native-title-v243/evidence/{title-gui-observer-original-words,title-gui-observer-arm,title-gui-exact-capture-writers,title-gui-original-queue-sort,title-runtime-begin-end-binding}/`。观察器未在生产 Boot 安装；`0xc50290`、Polygon/Blend/Dev、glyph、真实 clip、原着色语义和共享 GXM compose 仍未闭合。

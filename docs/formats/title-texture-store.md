# 标题 TEX 直读：TTX v1 / v2

适用输入：MHGU 1.4.0 Switch `warning_eng.arc`、`title_eng.arc`。`tools/mhxx/stage_title_textures.py` 复用 `Arc.member_data` 严格解压。身份不是文件名或 GUI 顺序，而是**原 80 字节 ARC 表条目**。文件名 `<sha256(key)>.ttx`；同键不同内容拒绝。只消费本机原件，不更改原 ARC 或部署 ARC 原压缩体。

TTX v1 为 144 字节小端头：`TTX\0`、`u32 version=1`、`key[80]`、六个 `u32`（width、height、format、level0Bytes、sourceMips、payloadBytes）、`sha256(payload)[32]`。format 0/1/2 为 BC1/BC3/RGBA8。头之后仅 GXM-swizzled mip 0，两个长度字段相等。转换先去 Tegra GOB/sector 排列，再转 GXM；不能直接对 Tegra 原像素做 GXM swizzle。验证对全部 23 个成员逐段反 swizzle 后按独立 GOB 公式与源字节比较，非单纯置换往返。11 BC1、7 BC3、5 RGBA8；20 个单级，三个 RGBA8 是 11/11/9 级，TTX v1 不表示完整 mip 链。分别按 256 KiB 分配时，该批若全驻留共需 35,651,584 字节 CDRAM，不预加载整个集合。

```sh
R=build/native-title-v243
python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/title-textures-new" -- \
  python3 -B tools/mhxx/stage_title_textures.py \
  --romfs references/repacks/switch_pack/updated/romfs \
  --out "$R/title-textures-new"
```

加 `--full-mips` 时，20 个单级文件与 v1 逐字节相同；三份 `HD_dl00/01/02_HQ` 用相同 144 字节头、`version=2`，只接受已核实的方形 RGBA8 完整链（1024²/1024²/256²，11/11/9 级）。`level0Bytes` 保持首级字节数，`payloadBytes` 和 SHA 改为整条链的长度和散列。按原 TEX `+0x14` 表逐级取 `max(w*h*4,512)`，去原 GOB/sector 排列和 padding，逐级 GXM swizzle 后紧接拼接；没有重新生成 mip 或更改像素。父验证 `title-textures-native-full-v2/` 的全部 31 级逆置后的纹素与独立 GOB 解析原源一致。整链分别 5,592,404／5,592,404／349,524 字节。

离线 v2 的紧排列与 Vita3K `renderer/src/texture/cache.cpp` 的方形 RGBA8 路径一致，仅作为辅助。Vita 直读层已支持 v2：probe 验整链 SHA，lazy load 再核版本、尺寸、级数、首级及整链长度和 SHA，分配按整链向上对齐至 256 KiB，再向 `sceGxmTextureInitSwizzled` 传入级数（Vita3K 实现编码为 `mipCount - 1`）。v1 历史 mip0-only 文件可识别但不能装载，不把它当完整链。这部分通过严格 ARM 编译，**尚未验证 Vita 实机采样**。

原版 `rTexture` factory 仍只启单级：`0xd51540…0xd517e8` 依据优先级和质量槽选择 base／级数，`+0xe4` 是头部解出的原深度，`+0xe8` 由头部尺寸移位量加跳过的首级数得到，不是 mipCount。`0xd51a84` 的读取／临时 mip 指针不能并入现有的无像素低层构造分支。整链支持不等于原版已使用三份多级纹理。

## 多级 TEX：原版选级与实际消费的字节（静态已核，native 注入边界）

**质量槽来源是 BSS 静态指针，不是每个 `rTexture` 的字段。** `0xd51540 ldr r0,[pc,#0x5a0]`（字面量 `0xd51ae8=0xce780c`）与 `0xd51710 ldr r0,[pc,#0x3d4]`（`0xd51aec=0xce7644`）分别在 `0xd51550`／`0xd51718` 以 `ldr r0,[pc,r0]` 取到**同一个** GOT `0x1a38d64` → `0x2326ad0`，该地址落在 BSS（`bss_start…bss_end` 内），静态值为 NULL。

- NULL 分支（`0xd5155c beq 0xd51580`、`0xd51724 beq 0xd51748`）：base level `q=0`、跳过级数 `g=1`（`0xd51748 mov r0,#1`），于是 `count = mips - q - max(g,0) = mips-1`，三份 HD 分别是 10／10／8 级。
- 非 NULL 分支：`q = clamp(vtbl+0x48(rTexture+8) + 2 - (([rTexture+0x50] >> 8) & 7), 0..5)`（`0xd51560…0xd5159c`，其中 `0xd51578 ubfx r1,r1,#8,#3` 就是 factory 在 `0xdca968 bfi r0,r1,#8,#3` 写入的优先级位）；`g = vtbl+0x4c(rTexture+8)`，`g>=1` 时按 `0xd51750…0xd5175c` 清位。约束是 `N >= q+8` 且 `mips >= q+1`（`N = log2(max(W,H))+1`），所以 11 级纹理 `q<=3`、9 级纹理 `q<=1`。
- **运行期未定**：谁初始化 `0x2326ad0`、两个虚调用（`+0x48`／`+0x4c`）的实际返回值、以及 `[0x2326998+0x29]` 都未静态闭合，因此 `q`／`g` 的真实运行值未证；不能把 NULL 分支的 `q=0,g=1` 当成设备结论。

**原低级构造消费的是原 Tegra 布局的连续 span，不是我们的 GXM 链。** `0xd51a84`（另一路 `0xd51a34`）以 `(low, W>>q, H>>q, count)` 加栈上 `{1, format, src@+0x18, 0x10@+0x1c}` 调 `0xd09098`；`0xd084a4` 按 `[low+0x14]` 从临时 src 复制到 `low+0x1c4`，随后 `0xd51a38…0xd51aa0` 经分配器 vtable `+0x34` 释放该 src——即 low 只保留一份原布局的 CPU 拷贝。span 取 `offset[q+count] - offset[q]`，offset 表在原 TEX 头 `+0x14`（`u32[mips]`，头长 `20+4*mips`）。

实测原 span 与本项目 TTX v2 GXM 链**长度和字节都不同**。注意原代码取的是 `offsets[q+count]-offsets[q]`（`0xd51854/0xd51858`），`g=1` 会把最小的 1×1 那一级排除在外，所以实际 span 比 ARC payload 少 512 B（`title-tex-multilevel-original-span-v4`）：

| 成员 | 尺寸／格式／级数 | 原 header | 原实际 span（q=0,count=mips-1） | ARC payload | TTX v2 GXM 链 |
|---|---|---|---|---|---|
| `HD_dl00_HQ` | 1024² RGBA8 11 | 64 B | 5,593,600 B | 5,594,112 B | 5,592,404 B |
| `HD_dl01_HQ` | 1024² RGBA8 11 | 64 B | 5,593,600 B | 5,594,112 B | 5,592,404 B |
| `HD_dl02_HQ` | 256² RGBA8 9 | 56 B | 350,720 B | 351,232 B | 349,524 B |
| `font_festa_00/01_HQ` | 1024² RGBA8 11 | 64 B | 各 5,593,600 B | 各 5,594,112 B | 未生成 |

**因此的合同（不是可选实现细节）**：native store 只索引 `source_mips == 1` 的成员；三份 HD 与 10 张 `font_festa_*_HQ` 字体页必须**拒绝 native 注入**——不建 low、不写 `rTexture+0xd0`，保留原 `Load`／ARC 路径。要支持多级，只有两条合法路线：离线同时保留**原 offset 表＋原 Tegra span**（含 floor-512 填充）交给原构造，或者另建独立 GXM 接缝并明确它不是原 span。任何情况下都不得把 TTX 的 `source_mips` 冒充 `+0xe4`／`+0xe8`、不得强制 mip0、不得把 GXM-swizzled 字节传给 `0xd09098`。未来的 detour 还必须原样保留 `+0x50` bits8..10 优先级、`+0xd0`、`+0xd4/+0xd8`、`+0xdc/+0xe0`。

**fall-through 已实现（静态，未实机）**：detour 现按该合同闭合原路径语义。`nr_tex_factory`（`src/aot/hle/native_resources.c:1251`）在 probe 失败（该 key 无 TTX 行）或 probe 成功但 `source_mips > 1` 时返回 `NR_TEX_ORIGINAL`（`:1280`／`:1289`，两处都在发布 scope 之前），TEX 分支随即用**调用者原始 `Cpu` 和它自己的原 MtArc stream** 调 `fnhook_call_original(c, 0xdca65c)`（`:1495`）——与 sound 四类 `nr_sound_passes_through`（`:1412`，调用点 `:1508`）同一模式：不建 scope、不关联 binding、不 release、不写 guest，也不代填 `q`／`g`／`+0xe4`／`+0xe8`（选级仍是原 `rTexture::Load` 自己的事）。`source_mips == 1` 的单级已审路径逐字未动，其他 TEX 形状（declared 尺寸、格式码、空尺寸／payload、stream vptr／Size／declared 身份）仍 `R0=0`，其他类型闸门与毒化策略不变。`nr_tex_log_first_pass`（`:1363`）按原因各持独立计数，并在某 key digest 首次放行时限一条 LOG（每原因 16 个 key 的日志预算，超出只计数不再打），“multi-level original path”与“no TTX original path”在日志里可分。于是“拒绝 native 注入”不再等于“该成员取不到”：`title_eng`/`warning_eng` 已 verbatim 部署，原 `Load`／ARC 路径完整可用（审计 `title-arc-support-audit-v1`：`title_eng` 41 条目中 38 有路径，缺的正是 `HD_dl00/01/02_HQ` 三条多级；字体页无 TTX 行同样落到这条路上）。**仍开放**：多级纹理的 GXM 渲染——`title_texture_binding` 只关联单级，多级 low 的采样不在已审范围。字体页运行期内容那条（旧硬冲突 2）的前提已被下节的更正推翻，图集上传链见其后的「字体图集上传链已接」专节。本轮证据只到静态与链接：`tex-multilevel-passthrough-compile-probe-v1/v2`（严格 ARM 编译 rc0、无告警）、`-archive-v1`（434 对象）、`-production-link-v1`、`-scene64-link-v1`、`-inspect-v1`（两个 ELF 无 strong U，Scene64 诊断 ELF 仍为 `fa2ba849…41d6`，该场景根本不链接 `native_resources`，故逐字节不变），未跑设备。

历史失败保留：`title-tex-quality-dti-vslot` 把 `0x5e9ce0` 当成质量 vtable，实际指向字符串 `FestaScene`，该结论作废。本文件早先一度把“原 span”写成整个 ARC payload（5,594,112／351,232），已按 `offsets[q+count]-offsets[q]` 纠正为上表的 5,593,600／350,720。

### 无像素 low 能否用于多级（静态已核）

结论：**同一个 Load 接缝就能拦多级，且无像素 low 不会缺数据崩溃**，但两个硬冲突使它目前仍不得开启。

- 接缝：factory `0xdcac80 blx r2`（= vtable+0x2c = `0xd51464`）返回 LR `0xdcac84`；选级全部在 Load 体内（`0xd51540…0xd51ae0`），入口 detour 令 R0=1 返回即可绕过 `0xd51a84`，不需第二个接缝。
- 无像素 low 仍有全尺寸缓冲：`0xd084a4` 先由 `0xd08a5c` 取得 storage size 写入 `low+0x14`（`0xd08a74`），再由 `0xd08b28` 调 `0xa6a4c4(size=[low+0x14])` 分配到 `low+0x1c4`（buffer 头 `low+0x1c0` 由 `0xa6a44c` 清 `+0x1c4/+0x1c8/+0x1d0`，`0xa6a480` 析构时按 `+0x1c8` 决定是否释放 `+0x1c4`）。`src==0` 时 `0xd08b3c` 的 memcpy 自然跳过，`0xd08b48` 只看 `+0x1d8`（format==6 才置位，本路径 `low+0x10=0`）。原版自己就用这个 ABI：`0xb597d8` 以 `src=0` 造动态 low。
- 两份 ABI 只差三项：`0xb5982c` 是 `(low,w,h,1)` + 栈 `{1,0x12,0,0,0,0,0,0x10}`；`0xd51a84` 是 `(low,W>>q,H>>q,count)` + 栈 `{1,fmt,0,0,0,0,src,0x10}`。`0xd09098` 只读栈字 `+0x00…+0x18`（`0xd090a4…0xd090e4`），`+0x1c` 的 `0x10` 它不读（那是兄弟 ctor `0xd0915c` 的 src/r3，见 `0xd091cc`）——所以差异只有 count、格式字节、src。
- CPU 副本的读取面很窄：构造期 `0xd08b30/0xd08b3c/0xd08b54`（len=`[low+0x14]`）、map 助手 `0xd0ab24`（`ldr r0,[sl,#0x1c4]`）、提交 `0xd0ad08`（`0xd0ad70` 取 `[low+0x14]` → `0xa6a61c`）。`0xd093ec` 只经 `0xa6a480` 释放、`0xd096a4` 只释放自身，都不读像素。
- NULL 质量槽下写入的元数据与现有单级路径**完全相同**：`+0xd4=1/w`（`0xd51524`）、`+0xd8=1/h`（`0xd51528`）、`+0xdc=w`（`0xd51500`）、`+0xe0=h`（`0xd51508`）、`+0xe4=depth=1`（`0xd51518`）、`+0xe8=首级跳过=0`（`0xd516d0 ubfx(lr,#0x18,#4)`→`0xd516d8`）；唯一差别是 `0xd09098` 的 count（`0xd51a5c r3=r8=mips-1`）。`+0x50` bits8..10、`+0x54`、`+0x58/+0x5c` 由 factory 写（`0xdca96c/0xdca950/0xdca938/0xdca93c`），factory 原样跑就保留。

**两个硬冲突（未解决前不得开启多级注入）**：

1. 仅凭 exact key + TTX v2 元数据**定不了**多级参数：`q`／`g`／`count` 来自 BSS `0x2326ad0` 的 `vtbl+0x48/+0x4c`（`0xd51540/0xd51550`、`0xd51710/0xd51718`），只有静态 NULL 时才得 `q=0,g=1,count=mips-1`。运行期若非 NULL，写死 `+0xe8=0`／`count=10` 就是错的。需对 `0x2326ad0` 与 `rTexture+0xe4/+0xe8` 下观察点才能定。
2. ~~**字体页不是只读预烘页**~~ → **前提推翻（按事实重写，见下节）**：本节早先假定 `0xd82a7c…0xd82b54` 的逐行 memcpy 以“该 low 的 `low+0x1c4`”为 dst，因而担心运行期改写 10 张预烘页、使静态 TTX v2 内容不符。逐地址复核的结果是：这段 blit 是**两个 low 之间**的搬运——源是 `font_festa` 页（`[font+0x90]+0xd0` 的页 low），目标是 `rGUIFont` 自建动态图集（`[font+0x78][slot]`），10 张常驻页本身**没有任何运行期写入**。于是“静态页会被 blit 改写”这一条不成立。

### 硬冲突 2 的更正（逐地址复核，父会话已抽查 memcpy 方向）

- `0xd0a87c` 的 out[0] **未必是 `low+0x1c4`**：它是 map 助手返回的 ptr，线性时 `[low+0x1c4]+ip`（`0xd0ab24`），块线性时 `[low+0x18]`（`0xd0acd8`）。把它一律写成 `low+0x1c4` 是错的。
- `0xd82808` 那次 map 的 out[0] 是**源**不是 dst（页侧 flags=0）；真正被逐行写的是图集侧那次 map（flags=1）的 out[0]。
- `0xd82bd4` 只到 `nvnMemoryPoolFlushMappedRange(low+0x1c0, [low+0x14])`——cache 维护，**不是上传**；`0xa6a61c` 在那条路上，不代替 texel 上传。
- 真正的上传在 `0xd82974/0xd82be8` 的 commit → `0xd0ad48 nvnTextureWriteTexels(low+0x3c, low+0x1f8 view, low+0x1fc region{0,0,0,W,H,1})` ＋ `0xd0ad68 nvnTextureFlushTexels`。
- 页侧 map flags=0 走 `nvnTextureInvalidateTexels` ＋ `nvnTextureReadTexelsStrided`（GPU→CPU 下载）；图集侧 flags=1 走 commit→WriteTexels/FlushTexels。**页只读、动态图集才是写入目标。**
- 身份链：`0xd08b74/0xd08bb0/0xd08bb4` 写 `low+0x3c = low+0x40`（NVNtexture）且 `low+0x34` = 同一地址，消费侧 `0xdc21bc` 读 `low+0x34` ⇒ 上传面＝采样面。low vptr `0x19914a8`。

旧的判定方法（在 `0xd82bd4` 断点读 `low+0x1c4`／`[low+0x14]` 比 SHA）仍值得跑，但它要证的已经不是“页会不会被改写”，而是“图集 staging 的实际字节”。

### 字体图集上传链已接（静态／链接，未实机）

上列两条 NVN 边在本项目里由协议 no-op 变成真实传输（`src/aot/hle/nvn.c` 的 texel 小节，`nvnTextureWriteTexels` 之前的注释块给出全部地址证据）。守卫与实现的细节见 [title-font-resident.md](title-font-resident.md) 的「图集链已接」一节；本文件只记下推翻旧结论所需的事实。两点与本文件直接相关的补充：

- 页侧下载的尺寸守卫是正面证明而不是猜测：用 `nvn_level_bytes`／`nvn_block_linear_bytes`（`src/aot/hle/nvn.c:1049/1067`）按 low 自身的宽／高／`low+0x22` bits8..15 级数算出的 Tegra block-linear 总长，1024² RGBA8 的 10／11 级正好是上表的 **5,593,600／5,594,112**，256² 的 8／9 级是 **350,720／351,232**，与 `title-tex-multilevel-original-span-v4` 和 ARC payload 两个实测值一一对上；紧排列会是另一个数，所以线性／块线性不会混淆。
- 本文件旧版引用的 `nvn.c:1853` “no native backend reads that storage”与“texel 入口一律 no-op”已按事实收窄：`0xd82bd4` 那条 cache 维护仍走 `nvnMemoryPoolFlushMappedRange`（注释已改写），而 `0xd0ad48` 的上传在受审情形下是真传输。原调用者 `0xd0ad48` **只传 3 个寄存器**（`low+0x3c, low+0x1f8, low+0x1fc`），故 `nvnTextureWriteTexels` 的第 4 参 `data` 是调用者 r3 的残值，只入日志、永不解引用。

其余情形（非该身份、非 RGBA8、region 非 level0 全幅、尺寸／级数越界、目的 span 或 stride 不可用）仍是 no-op，各带独立计数与原因，不假成功；once-per-name 日志语义不变。硬冲突 1（`q`／`g`／`count` 来自 BSS `0x2326ad0`）仍未解决，多级注入依旧不得开启。证据：`build/native-title-v243/evidence/font-atlas-chain-{compile-probe,archive,production-link,scene64-link,inspect}-v1..v3`（同一管道的三次运行，`-v3` 与当前工作树一致；严格 ARM 编译 rc0 无告警、435 对象、双链接 rc0、两个 ELF 无 strong U，Scene64 诊断 ELF 仍 `fa2ba849…41d6`），未跑设备。

另：low 的级数只在 `0xd0811c` 由 count 打进 `low+0x22` bits8..15。原版仍然不读 `low+0x22` 去做采样，所以 GXM 的 11 级对原版不可见，也没有原版指令能比较两者；本项目的 AOT NVN 现在会在受审的字体形状下读 `low+0x22`（下载校验总长、上传要求 `count==1`）与该 low 的像素存储，但那是 `src/aot/hle/nvn.c` 的 texel 小节的守卫，不是原版的读取行为，两者不得互推。`+0xe4/+0xe8` 在已核目标区域（GUI 记录 `0xc4fe10/0x742aa0`、消费 `0xdc1fa8/0xdc21bc`、字体页 `0xd82704`、字体绘制 `0xd9488c`、low 构造／析构）均无读取，但 main 内 `ldr [rX,#0xe8]` 约 1101 处（含 pc 相对），静态无法完全排除质量／流式对象。

证据：`build/native-title-v243/evidence/{title-tex-quality-slot-parent-verify-v2,title-tex-multilevel-original-span-v4,title-tex-load-quality-branch-exact,title-tex-original-ctor-review}/`（`…-span-v1/v2/v3` 与 `…-verify-v1` 是本轮失败的归档路径／引号／前缀错误，原样保留）。

## 绑定原版对象与提交点（静态，不是设备运行证据）

以下地址是 guest 地址，原 NSO raw 减 `0x200000`。

- ARC factory 的入口匹配 LR `0xd3a7c0`，原 `Load` 虚调用在 `0xdcac80`，返回点为 `0xdcac84`。`rTexture::Load` `0xd51464` 先以 `0xa260d4` 包装传入 stream，再由 `0xa2710c` 读取；后者 refill 走源 stream 的 `+0x34`，跳位助手 `0xa26fe4` 也是由读补充缓存，不把 guest TEX 改成 TTX 字节。原尺寸/倒数在 `rTexture+0xdc/+0xe0` 和 `+0xd4/+0xd8`，计算出的 low 指针写 `+0xd0`。构造 `0xd09098/0xd0915c` 共用 `0xd084a4` 不是 GUI 专用调用，不能全局短路。
- `rGUI` 纹理表来自资源头 `+0xe8`，步长 0x40：`0xd80774` 取首项 `+0x28`，`0xd808b0` 写 resolver 返回值。`0xd80884`／`0xd808ac` 的这条分支与 `rTexture` 共用 DTI GOT（`0x1a3f6e0 → 0x23255d0`），另一个 DTI 分支不在该结论内。GUI `0xc4fe10` 调 `0x742aa0(ctx, entry)`，读 `[entry+0x28]` 再读 `+0xd0`，更新 draw context 的 `+0x2054`。不能按文件名或最近载入猜绑定。`0xd096d4` 是 release 而非必然销毁；真正的 low 析构 `0xd093ec` 可经 vtable 或 deleting dtor `0xd096ac` 进入。GPU 完成前不得释放仍被 draw 引用的槽。
- `0xc4fdc8` 写 `ctx+0x1d8=0xd7376b18`；低 12 位 `0xb18` 是 MFX `TGUI`，包含 `VS/PS_GUI_{Polygon,Texture,Blend,Dev}`，不等同于一个纹理 shader。`0xc4fd88` 的 GOT `0x1a3efb4 → 0x1992628` 在 `+4` 读出 selector 1；这才对应 TGUI 第二对 `VS/PS_GUI_Texture`。Texture 的 IA `0x117`（`IA_GUI`）声明 Position、Color、TexCoord；`0x2d7` 的 `CBGUIMatrix` 含 `fGUIMatrix`，`0x2db` 的 `CBGUICoord` 含 `fGUIUVClamp`／`fGUIInvTextureSize`。原 `0xc4eca4` 将矩阵存放地址写 `ctx+0x18bc`；`0x742c00…0x742de0` 的 `entry+4 & 4` 分支写 `ctx+0x18dc` 所指的 UV 参数。不同变体如何解释这些字段仍须分别确认。
- GUI 四顶点 `0xc50224 → 0xc50234 → 0xc5023c`，分别调用 `0xa826fc`／`0xb3eff4`／`0xa82760`，每顶点 24 字节。原缓冲指针链为 `[0x1a38eb8] → 0x232668c` 单元，再取活动对象 `+0xb0`，加原顶点偏移（`gui+0xbc`，送入 `ctx+0x138`）。这是 `0xc4feb4` 路径，不覆盖 `0xc50290` 或字形等。`uMovie` 对应 `0xb5b888 → 0xb5b898 → 0xb5b8f0`，每顶点 16 字节；公共 `0xa86cbc` 只是资源描述处理，不提供统一顶点或帧边界。
- `0xb3eff4` 增加 `ctx+0x6c` 是**录制命令**，同时写 `ctx+0x3c` 所指的 8 字节排序记录（key、命令指针）。原 `0xdbe9c8` 消费排序后的范围并可合并 draw，不能以录制回调顺序当实际绘制顺序。`0x741624` 从 `gui+0xcc` 的 selector 选 blend，但另有遮罩覆盖分支；`0x741844` 从 `gui+0x108` 的低四位选择采样（前四项 `SSWrapLinear`、`SSClampLinear`、`SSWrapPoint`、`SSClampPoint`）和 UV 函数。不能用 `ctx+0x54` 当 blend 状态。
- 原版 acquire 实际入口 `0xa6a28c`，普通帧由 `0xdc0874` 尾跳（`0xdc0bdc`），入口在 `0x5dae28` 等处调用。其 `r0 = renderer+0x34100`，对应 `0xdc05cc` 调 present `0xa6a30c` 时传入的同一字段；初始化 `0xdbc454` 也是 acquire 调用，不是普通帧。普通路径 `0xdc0874` 先结束上一帧再 acquire；不能用 acquire 回调清掉上一帧尚待提交的数据。原 present 前有 `0xdbe66c → 0xdbe7dc → 0xdc0524`；仍须把**实际排序消费**的 draw 与该帧和目标对应，不能只因共用 wrapper 就假定录制与提交同线程。

### 消费期只有 `low`：绑定反查（只查不取）

GUI 消费路径在绘制期只持有 low：`0xdc1fa8` 以 `w0>>16` 取出 low，`0xdc21bc` 读 `[low+0x34]`，而 record 槽本身不回指 `rTexture`（`rTexture+0xd0` 只在 `rTexture` 侧）。因此需要一个由 low 反查同一 entry 的 `guest_rtexture` 与完整 `TitleTextureInfo` 的接口，再由调用方自行调用既有 `title_texture_binding_acquire(rtexture, low, …)`。该反查只查不取：不 acquire、不 load、不碰 GXM、不建 owner、不写 guest 内存，不是第二条 acquire 路径。

该 entry 只由原 `Load`／factory 接缝以 exact key/info 建立，所以这是**同一 Load 内已证 pair 的反查**，不是录制快照、不是排序队列观测，也不构成跨帧指针配对。`title_texture_binding_resolve_low` 在同一互斥锁下只统计 `tb_entry_live()`（未 retire、未 load-failed）且 `guest_low` 相等的 entry：恰好一个返回 `OK` 并回填 `guest_rtexture` 与完整 info 值拷贝；零个返回 `OK`、`*found=false`；两个及以上返回 `CONFLICT`、`*found=false`，不回填、不标记、不改任何 entry。retired／load-failed 的 entry 不参与计数，也不会因此复活；唯一性不满足即 `CONFLICT`。

调用方在使用结果前仍须自行校验当前 guest 态 `[rtexture+0xd0]==low`（`rTexture` vptr `0x19936dc`、low vptr `0x19914a8`）；本模块不读 guest 内存、不做该校验。返回 `OK` 也不代表纹理已装载、已 lease 或可绘制——acquire、live lease 与 GPU 完成仍是各自的前提。GUI 消费侧尚未接入该调用，这里不声明已接通绘制或已出画。

## 单级原版 factory 接入（已交叉编译／链接，未运行）

`native_resources.c` 只在原 ARC LR `0xd3a7c0` 和原 TEX key 下启用。`title_texture_probe` 用 `sceIo` 验证 exact key、长度和 payload SHA，不初始化 GXM；缺失、错误或 `sourceMips != 1` 明确拒绝。保留 MtArc stream（`0x1992740`，Size vslot `+0x4c → 0xd3ab94` 读 `+0x1c`，即原未压缩长度）和 `0xdca65c` 原 factory。原 `Load` 仅在 `0xdcac84`、同 stream、`rTexture` vptr `0x19936dc`、`+0x54` 长度和空 `+0xd0` 一致时接管。

调用原 `0xd0804c(0x210,0x10)` 与 `0xd09098`，按原动态纹理调用 `0xb5982c` 的无像素输入 ABI 构造 low；`0x1a43bcc → 0x19914a0`，low 实际 vptr `0x19914a8`。与已验证 TTX 关联成功才更新 `rTexture+0xd0…+0xeb`，并由原 factory 发布；返回（含 cache）须能匹配同对象/low/key/尺寸/格式/mips/SHA，否则拒绝。原 `0xd093ec` retire 不做 GXM。后续渲染侧 acquire 才可创建真实 GXM 描述符，且必须重新验证与 probe 相同的内容，GPU Finish 后才允许回收在用资源。

另有精确的原 cache 命中：`warning_eng` 和 `title_eng` 各有相同的四个法律／厂牌纹理。两 ARC 的 raw key 前 76 字节相同，只有最后的 payload offset 不同；原 TEX 解压数据及 TTX 实体各自逐字相同。未进入 scoped Load 的原工厂返回允许该 offset 差异，但仍须匹配同一活 pair、完整元数据与 SHA；新建仍用完整 80 字节 key，后续文件直读也不会改为另一 key。

证据：`build/native-title-v243/evidence/{title-textures-native-stage,title-texture-source-compare,title-tex-original-ctor-review,title-single-tex-link-inspect-v3,title-cross-arc-texture-identities,title-tex-cache-alias-arm,title-source-mip-texels-v2,title-textures-native-full-inspect,title-full-mips-runtime-arm-v1,title-tex-load-quality-branch-exact,title-runtime-begin-end-binding,title-gui-original-queue-sort,title-gui-original-blend-writer}/`。前两次 ELF 审查脚本分别错用 manifest 字段名、把生产 `--whole-archive` 的符号存在当作安装，记录保留；v3 检查了归档实际引用和 Boot 调用。GUI capture 不安装、纹理 GXM acquire 尚无调用方、两个 ARC 索引仍 inactive；不声明出画。

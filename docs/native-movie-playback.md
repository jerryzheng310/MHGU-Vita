# 原片 CG 播放：PSV 已验收技术基线

## 验收范围与保留入口

用户确认 **“CG播放已符合预期”**。对应独立 v16 播放器在实体 PSV 上播放实际 `nativeNX/movie/movie05.mp4` 的转换流，画面、声音与顺序符合本轮预期。本轮顺序修复未重新编码或替换已有转换流；更早的兼容准备可能包含有损编码，见[离线准备](native-media.md)。

- 已验收源码提交：`5793690`；程序 `build/vita-vpk/avc-loop-probe-v16/MHGU-AVC-LoopProbe16.vpk`。
- 启动日志清旧维护版：`build/vita-vpk/cg-playback-current/MHGU-CG-Playback.vpk`。只改日志生命周期，保留原验收包不覆盖；维护版另有交叉编译／产物检查，未追加实机功能验收。
- 资源：`build/vita-first-native-release-v1/avc-abi-probe-assets-v1/MHGU-AVC-ABI-Probe01-Resources.zip`，SHA-256 `d77b0cd799edd1fa62015f36a07d848321336846616a0eadf748e828ca526bd3`；解压根 `ux0:/data/mhxx/`。
- [精简验收摘要](evidence/vita-first-native-release-v1/avc-accepted-v16-summary-v1/summary.json) 保存程序、资源及源码 SHA；[原始实机记录](evidence/vita-first-native-release-v1/avc-accepted-v16-capture-v1/metadata.json) 与同目录日志保留。

这是**独立原片 CG 后端验收**，不是原版游戏启动、开场 movie00→菜单、完整 movie::Decoder 视频 ABI 或整个游戏流程验收。随后 A/B/C 阶段日志没有全部跑完，不写“三组全 PASS”。

## 实机计数（不得改成固定假设）

| 项 | v16 真实结果 |
| --- | --- |
| 视频 | 1535 预期 / 1535 解码 / 1535 呈现；缺失、重复、额外均 0 |
| 正常输出／排空 | normal 1531，Stop 输出 **4**，Stop 调用 5 次（最后一次无输出） |
| 显示队列 | 4 槽，最大 pending=3；结束 pending=0，next rank=1535；溢出／未知 tag／rank 冲突均 0 |
| 音频 | 2403 AU、2403 Output 块、2,460,672 个已提交样本；drain rc=0 |
| 实际 AAC 需求 | wordLength=16，maxEsSize=1792，maxPcmSize=4096 |
| 时间边界 | source clipEnd=51,251,251 µs；提交音频=51,264,000 µs，不能把提交量当已播时钟 |
| 清理 | PREVIEW decoder/library/DPB/out0..3 全释放；GPU scanout/context 按既定策略留至进程退出 |

早期单槽观测曾为 normal 1533 + Stop 2；**尾帧数不是常量**。必须持续调用真实 Stop，处理每个实际输出，到无输出结束，保留有界安全预算（当前 8），不能硬编码补两帧或把 0 PCM 当 EOF。

## 关键问题与修复

### 1. 直接复用公开 SDK，不能创造启动前置条件

AVC 链接 `SceVideodecUser`，真实 Init→Query→Create→Decode→Stop→Delete→Term 的返回值决定状态。旧 `IsLoaded(AVCDEC=0x54)` 在实机返回 INVALID_VALUE，不能由此判定解码器不存在，也不能重新解释为 UNLOADED。

AAC 的 AUDIOCODEC 查询也曾返回 INVALID_VALUE。`native_aac` 只用公开 ID：成功 Load 才持有模块引用；Load 未成功仍由真实 Init 决定能否使用，不能伪称取得引用，不 Unload 未取得的引用。ALREADY_INITIALIZED 也不是本实例拥有 library 的成功证据。

本机 SDK 未给出类型化 Stop/AvailableSize 声明，使用的公开客户端依据：

```c
int sceAvcdecDecodeStop(SceAvcdecCtrl *, SceAvcdecArrayPicture *);
int sceAvcdecDecodeAvailableSize(SceAvcdecCtrl *);
```

AvailableSize 按客户端用途与 AU 大小比较，不把模拟器行为当硬件语义。固定公开源保留在 `evidence/vita-first-native-release-v1/avc-public-client-v1/`、`avc-public-drain-v1/`；不调用未证实的私有接口。

### 2. AAC 的返回需求不是调用者容量

`CreateDecoder` 后读取 `ctrl.maxEsSize/maxPcmSize`，再按 SDK 256 字节对齐分配并绑定 ES/PCM。SDK 的 AAC 1536 常量保留为本实现逻辑输入上限，**不能用它拒绝 Create 返回的 1792 字节 ES 需求**，也不能在每次 Decode 前把返回需求改回预设值。

当前策略上界为 ES 64 KiB、PCM 8192 B，明确是应用安全限制；实机需求为 1792/4096。记录实际需求、分配量与 wordLength，检查 16-bit、真实容量及完整 ADTS 长度。`SceAudiodecInfoAac` 是 **0x14 字节**；原片 ASC bytes 为 `11 90`，ADTS profile=AOT−1，生成 ASC 时须 `profile+1`。

store 的 `read_audio_frame` 返回原文件完整 ADTS，直接送 `native_aac_decode_adts`，不剥头、不合成包或 PCM。Create 后 InfoAac 不回显的早期推断已被实机五字段全部正确的记录否定，不再沿用该解释。

### 3. AudioOut 正返回值不能当负错误

本机 `sceAudioOutOutput` 实际返回 **+1024**；旧 `rc != 0` 判断在首块中止线程，造成无声。现在仅 `rc < 0` 判错误，保留原始正值。计数来自配置的 1024 帧块，**不把 +1024 擅自解释为已播样本或字节数**。

使用 MAIN、48 kHz、S16 双声道；端口 0 有效。本机头文件使用 `libSceAudio_stub.a`，没有 `libSceAudioOut_stub.a`，也没有可猜的 Start/Stop/Close；首次 Output 开始供音，`Output(port,NULL)` 为真实排空，结束用公开 ReleasePort。

音频独立 pthread 持续供 PCM，拥有独立 MovieStore，避免与视频串行阻塞或跨线程使用单调用者 store。worker 不写主日志，通过有锁快照报告；join 成功后才允许关闭 store/decoder/port，失败保留真实 owner。

### 4. GXM 以已验收场景的真实状态为基线

- GXP 原始数组地址未对齐曾使 ProgramCheck 返回 `0x805B0005`。当前使用 16 对齐、进程生命周期的程序存储，完整字节比较；16 是已验证选择，不伪称 SDK 公开最小对齐常量。
- 后续 Draw 的 `0x805B001F` 在本机公开头未定义。W1 禁用深度配置失败，W2 **真实 S8D24 tiled + Front/Back ALWAYS + depth-write disabled** 组合通过；沿用该组合，不根据未公开码编造官方错误名称或过度隔离单一状态。
- 不以 `GetComponentCount(in_uv)==2` 等自造门槛拒绝同一套已验收 shader。矩阵上传 16 floats、tint 上传 4；每 Draw 绑定程序后各取新 Reserve，再写入并 Draw。
- LINEAR_STRIDED 不调用占用 stride 字段的 MinFilter 设置。纹理 RGBA→ABGR 使用已验证路径，不做 CPU CSC／缩放／软件渲染。
- Draw→EndScene→Finish 后再提交；NEXTFRAME→WaitSetFrameBuf→Get(IMMEDIATE) 验证锁存。scanout 为两块 2MiB CDRAM；不猜显示队列或 PB/viewport workaround。

### 5. 节拍正确不代表图像顺序正确

早期 present 约 37 ms，直接 GPU 映射真实解码 payload 后降到约 8–15 ms，取消每帧 2MiB uncached 拷贝。随后即使记录点约每 2 VBlank / 33.37 ms 更新，用户仍见卡顿，不能用 late 计数或平均吞吐否定实际观察。

v15 的 16 点原始样本与同一 H.264 的离线显示序特征比较：独立 RGB L2 最近候选 87/87 对应返回 tag 指向的显示编号，序列有 40 次倒退，例如 `…5,8,6,7,12,10,9,11…`。L1 为 84/87，整组逐字节 exact 仅 1/87：这是当前片段的顺序证据，不是整帧等价／通用 SDK 保证。

**有效修复是保存真实图像，而不是只排序标签：**

```text
选空闲物理槽 → 单次 Decode(cap=1) → 验证实际输出／guard／metadata
→ 唯一 tag 映射源显示 rank → 保留真实槽和小 metadata
→ 只有 next rank 到齐才呈现，成功 Finish 后还槽
→ EOF 的真实 Stop 输出也入同一队列，全部呈现且队列为空才结束
```

四槽共 8MiB，所有调用 `numOfElm` 仍为 1；旧 cap=2 配置在实机首帧被拒，不能把四槽误写为一次四输出。无整帧 memcpy；未知/重复 tag、rank 冲突、槽耗尽均显式失败，不覆盖未显示图像、不丢帧、不补假帧。当前片段完整实机队列最大 pending=3。

节拍采用首个真实锁存的 VBlank 计数作参考，查询到的刷新率只作理论换算；先 Draw/Finish，再按真实 counter 等提交时隙，异常明确回退墙钟，不猜 60Hz。保留实际 interval/错过时隙观测，不以 startup 相位偏差称低帧率。

### 6. 所有权与日志不是可忽略的诊断细节

GPU Finish 后、**成功解除精确 payload 映射后**才释放对应物理槽；失败不 Free。Delete／Term／Unmap／Free 失败均静态保留实际 ctrl、UID/base/bytes/owned，阻断后续 case，不能只留 boolean 或栈上对象。UID/handle 0 均是合法值。

播放阶段只保留有界采样与批量日志，完整守卫／扫描留在原 A/B/C 测量阶段。不能让逐 AU 刷盘与整帧审计冒充正常播放性能。16 点相同也不等于整帧相同。

用户最新日志规则：维护中的程序每次启动，先删除各自旧运行日志，再独占新建本次文件；同一进程只初始化一次，后续 append 只能追加本次新文件。并发初始化未完成或新建失败时仅 console，不混入旧日志、不每行再删除；宿主构建 evidence 仍使用独立目录，不因运行而自动清历史。

## 主线复用与未完成项

参考实现：`avc_probe_main.c` 的 native AVC／四槽队列与所有权，`avc_probe_video.[ch]` 的真实 GXM 呈现，`avc_probe_audio.[ch]` 的 AAC/AudioOut worker，`native_aac.[ch]`、`movie_store.[ch]`。抽取时移除 ABC／CONTENT 测量闭包，不能把独立入口直接当生产 game boot。

下一步复用这些后端，核实原 `movie::Decoder` 视频输出/元数据/lease，再接 `src/aot/hle/movie.c`。guest Buffer／句柄仍按原 AAPCS、guest 分配与协议，绝不能把 native RGBA 指针或 Vita UID直接塞入 guest 对象。不重写基准已有原函数，不恢复 RomFS。

- 单片验证不代表其余 9 段 CG 已逐一上机。
- 音频时钟目前只是首次 Output 提交墙钟锚点，设备播放延迟未知，未使用 GetRestSample 伪装已播时钟。
- skip/discard/gapless 尚未落实；该片记录 discard padding=612，提交音频比 source clipEnd 多约 12.75ms，主线必须明确处理，不宣称已精确裁剪。
- 原版开场 CG→可操作原版菜单（BGM/音效）仍是下一正常实机节点；本轮 CG 专项已结束，不继续按函数发探针包。

用户已授权在本文件与验收摘要提交后，清理本轮旧 AVC 包／中间产物／审查日志；保留当前可用包、纯资源、原始输入、用户 debug、Scene64 与上述最小验收/公开 ABI 依据，Git 历史不改写。

## 原版 `uMovie` 选帧与绘制（v243 静态复核，未验收）

以下均为 MHGU 1.4.0 `main` 的 guest 地址（NSO raw 加 `0x200000`）。**解码暂存与呈现是不同的环，不能在 Decoder Acquire/Submit 时抢先显示。**

1. worker `0xb5ca38` 按 `[player+0x244]&15` 生产 NV12，`0xb5ccc8` / `0xb5cce4` 拷到 16 槽 `player+0x1c0/+0x200`；UV 源地址受 `[decoder+0x6f0]` 影响。该环不被 GPU 直接读取。
2. `uMovie` 的更新 `0xb59ac0` 在 `0xb59c88–0xb59cb0` 把 `this+0x8c/+0x90` 持有的 **目标缓冲**作为 `frame+8/+0xc` 传给 `0xb5c0f4`。该函数在 `0xb5c324–0xb5c374` 由 `[player+0x240]&15` 找消费槽，`memcpy(dst=frame+8 所指缓冲,src=Y 槽,w*h)`，UV 同理 `w*h/2`；随后回写该帧的时间。方向是 **player 槽 → uMovie CPU 缓冲**，无须假定 `subsdk0` 或未知回调往 `this+0x8c/+0x90` 填像素。
3. 原版按时间推进 `this+0xc4` 为 `(idx+1)%3`，以 `0xd0a87c` 锁住 `this+0x74+idx*4`（Y）和 `this+0x80+idx*4`（UV）；`this+0xc9` 为真才从上述 CPU 缓冲上传，随后通过 `0xd0ad08` 解锁。不把推进 index 等同于产生新有效帧。
4. `uMovie` 实例 vtable（cell `0x198c3e8`）指向 draw `0xb5af5c(this, ctx)`。`0xb5b4bc–0xb5b4d0` 从 `this+0xc4` 取所选 Y 纹理并更新 `ctx+0x206c`；`0xb5b5d0` / `0xb5b6cc` 取同一组 UV 纹理，对应 `ctx+0x2074/+0x207c`。同一 draw 更早在 `0xb5b090` 还有 `this+0x50` 资源链的单贴图分支，不能把整个函数无条件换成全屏 NV12。

生产后端应消费原版 **已选中的纹理与同批次绘制状态**，由原生 GXM 合成并使用同一个帧提交者；不能显示“最近解码帧”、从独立 CG 入口绕过原状态机，或和 guest 帧出口并发提交显示。以上证实原始缓冲与纹理的传递，不代表 GXM viewport／UV／色彩矩阵／帧同步已接通，也不是 movie00 在 PSV 上播放的证据。

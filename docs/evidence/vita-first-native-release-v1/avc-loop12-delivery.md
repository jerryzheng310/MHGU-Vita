# LoopProbe12：AAC 校验换到正确阶段 + present 零拷贝 + 分段计时

v11 实机（`avc-loop-psv-capture-v11/`）给出两条可判定的事实：

- **卡顿来自 present**：`avg_video_decode_us=2505`，但 `avg_present_us=37460`，源帧间隔 33367us；
  256/256 帧全部迟到，`worst_late_us` 单调涨到 6164881。解码不是瓶颈。
- **静音是我们自己判的**：`AUDIO aac-open result=5 stage=6 native=0x00000000`、`init_error=0 create_error=0`
  → `sceAudiodecInitLibrary` 与 `sceAudiodecCreateDecoder` 都成功，是 `created_decoder_supported`
  在 Create 之后要求 `SceAudiodecInfoAac{size,isAdts,ch,samplingRate,isSbr}`（`psp2/audiodec.h:155-161`，
  我们写入的**流配置**）原样回显；本机不回显 ⇒ 被判 `NATIVE_AAC_UNSUPPORTED`。校验阶段放错了。

## 改动

1. **`native_aac.[ch]`**：Create 之后只断言可正当断言的 create-time 字段
   （`wordLength==16`、`maxEsSize`/`maxPcmSize` 不超过我们声明的缓冲）；那五个字改为
   **观察并记录**进新增的 `NativeAacStatus.info_at_create`，不作致命；
   流一致性检查移到 `sceAudiodecDecode` 之后，**只在“报告了互相冲突的非零值”时失败**（0 = 未报告）。
   所有权、Term 配对、delete 顺序、ES/PCM 缓冲处理与 result/stage 枚举一字未动。
2. **`avc_probe_video.c` 零拷贝**：把 caller 帧 payload 以 `sceGxmMapMemory(SCE_GXM_MEMORY_ATTRIB_READ)`
   **映射一次**（进程生命周期持有，shutdown 才解映射），LINEAR_STRIDED 纹理直接建在该指针上
   → 每帧 2,088,960 字节的 uncached memcpy 离开关键路径。
   映射要求页对齐整页（解码输出块 2,088,960 = 510 页，成立；ABC 用的 `g_frame_scratch` 只 64 字节对齐，
   因此**按设计**继续走拷贝路径）。映射或纹理初始化失败时**显式回落**并记真实 rc，
   同一帧绝不混用两条路径：`path=direct_texture` / `path=copied_staging reason=... rc=0x...`。
   安全前提不变：present 返回前一定 `sceGxmFinish`，所以下一次解码不会与 GPU 读同一缓冲重叠。
3. **分段计时**：present 拆 `copy_us / draw_us / finish_us / latch_us`（`finish_us` 取 `sceGxmFinish` 真实区间，
   从 `draw_us` 里扣除），前 8 帧逐帧、每 64 帧与循环末汇总；原有 `audio_output_us`、`video_decode_us` 行与全部 present 语义保留。
4. **探针侧补充（父侧一次授权编辑）**：`sceClibPrintf` 在实体机上看不见，
   因此 `avc_probe_audio.c` 新增一行 `AUDIO aac-info ...`，把 `info_at_create` 五字与 `valid` 复制进持久日志，
   明确 `observed_only=1 gate=none`。

## 生产侧同步核验

`native_aac.[ch]` 生产也在用，因此重跑：`build/vita-aot-game/switch-1.4-v147` **archive rc0**、
**production 链接 rc0**、**diagnostic 链接 rc0**；GAMELIB_ID 仍 `7a0d2ff5f685605a`，ABI 418/418/418。
生产 ELF 159,963,564 B / `c32128676b521e0818b3bf7a1df5972a872c429d58448f79adc11227bdbf8ae9`；
**诊断场景 ELF 仍与 v145 逐字节相同**（`25cfc542…`）⇒ 已验收图形路线二进制未被本次改动触碰。
这是构建/链接检查，不是设备或功能验收。

## 交付与看什么

- 程序：`build/vita-vpk/avc-loop-probe-v12/MHGU-AVC-LoopProbe12.vpk`（115,125 B）；**资源包不变**。
  日志：**`ux0:/data/mhxx/avc-abi-probe-v12.log`**。
- 先看：`AUDIO aac-open`（期望 `result=0`）与新的 `AUDIO aac-info`（本机 Create 后到底报告什么）、
  `AUDIO au-done ... pcm_frames/output_pcm`、`PLAY frame-path path=...`、
  前 8 帧 `segment-timing`（copy/draw/finish/latch）与 `PREVIEW timing` 汇总的 `avg_present_us`、
  以及 `PREVIEW clip-complete`／之后 ABC 的 `MEASURE verdict`。
- 如实保留：`sdk-v1` 早于父侧那次探针编辑，判为过期产物保留，交付用 `sdk-v2`＋`self-v1`；
  子代理自报 6 文件 37 个 hunk、分多次定向编辑完成，记为偏差；`create-info`／`decode-info-conflict` 走控制台，
  持久日志由 `AUDIO aac-info` 承担。
- **不是**画面／声音／流畅／同步／排空／CG／菜单／可玩首版验收。

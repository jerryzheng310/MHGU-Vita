# LoopProbe09：接上真实 AAC + SceAudioOut，并按音频时钟同步

v8 实机（`avc-loop-psv-capture-v8/`）已经给出两件事：**W2 真实 S8D24 深度面被采纳并成功绘制**（`0x805B001F` 的触发源是“禁用深度面”），
而 A 组完整实测 **PASS**（预期 1535 = 输出 1535，normal 1533 + Stop 尾帧 2，无重复/缺失/额外）。
同一次运行里 B 组首帧 `sceAvcdecDecode` 返回 **`0x80620002`**（公开 `psp2/videodec.h` 只定义 `0x806208xx`），
干净收尾后旧门槛判定“未完成”而**跳过了按源时间的循环**——所以用户看到的是 **A 组无节拍的逐帧显示**，不是同步循环。

## 本版做了什么

1. **真实音频链**（新文件 `src/platform/vita/avc_probe_audio.c/.h`，仅探针使用）：
   `movie_store_read_audio_frame` 读出**未改动的完整 ADTS 帧**（`movie_store.h:14-17`，头部不重建也不剥离）
   → `native_aac_decode_adts`（`native_aac.h:158`，真实 `SceAudiodec`）
   → `sceAudioOutOutput(port, block)`，MAIN 口 **1024 样本 / 48000 Hz / 立体声**（每块 21.333 ms）。
   本机 SDK 事实：`audioout.h:3` 的 usage 指向 `SceAudio_stub`，**不存在 `libSceAudioOut_stub.a`**；
   `audioout.h:134` 是 `sceAudioOutSetConfig(int port, SceSize len, int freq, SceAudioOutMode mode)`；
   头文件**没有 Start/Stop/Close**，播放从第一次 `Output` 开始，`Output(port, NULL)` 阻塞到最后一块真正播出。
   因此不臆造 Start/Stop，`GetRestSample` 只记录、不当时钟；时钟只有一个：**已写样本 / 48000**。
2. **同步规则**：每帧视频之前先把音频输出到 `written_us >= 本帧源 PTS − 21.333 ms`，再做解码→上传→Draw→Finish→闩锁；
   这样“画完的那一帧”总是当前应当显示的帧，不需要第二块 staging，也不会显示比音频更晚的帧。
   音频不可用时退回原来的纯视频节拍并记 `sync=none reason=...`。
3. **矩阵门槛**：某组内出现**真实 SDK 拒绝返回码**记为测量结果并继续下一组（不再中止矩阵）；
   只有本地失败／日志失败／所有权异常才置 `stop_all`。预览门槛改为**“每个已尝试组都干净收尾 + A 组实测 PASS”**，门槛输入逐字入日志。
4. **循环阶段成本**：同步循环内**跳过**全帧哨兵重置与 522240 字扫描，直接把 decoder payload 交给 presenter
   （presenter 内部仍是 memcpy → 自有 staging → Draw → Finish → 闩锁，未改 presenter）；A/B/C 阶段守卫与全帧审计完全不变。
   日志 `pixel_audit=off phase=sync_loop`，每 64 帧与循环结束给出 audio／video／present 分阶段耗时、迟到次数与时钟差极值。

## 交付与验收边界

- 程序：`build/vita-vpk/avc-loop-probe-v9/MHGU-AVC-LoopProbe09.vpk`；**资源包不变、无需重传**。
- 日志：**`ux0:/data/mhxx/avc-abi-probe-v9.log`**（旧同名日志请先保留改名）。
- 8 个 TU（新增 `avc_probe_audio.o`）严格 SDK 编译／链接全部 rc0、零 warning；主 LSP 对 `avc_probe_main.c`/`avc_probe_audio.c` 0 错误
  （另有一条 auxiliary information：把 `O_WRONLY` 当作 `wrongly` 的拼写提示，属实保留，不改合法 POSIX 写法）。
- 已验收图形文件与冻结 GXP 字节 SHA 未变；SFO 仅 TITLE/STITLE 改变，TITLE_ID 仍 `MHGU00071`。
- 过程如实保留：`sdk-inspect-v1/v2/v3` 三次失败（两次是我方脚本在断言全部通过之后的写文件写法错误、一次是本检查脚本自身语法错误），
  交付检查用 `sdk-inspect-v4`；子代理如实回报 `avc_probe_audio.h` 为整体写后又做一次注释修正、两个已有文件是“一个逻辑变更集、多次 hunk 编辑”，
  均记为偏差、不重新归类为合规单次编辑。
- **不是**流畅度／音画同步正确性／颜色方向／排空／CG／菜单／可玩首版验收——这些要你在真机上看与听。

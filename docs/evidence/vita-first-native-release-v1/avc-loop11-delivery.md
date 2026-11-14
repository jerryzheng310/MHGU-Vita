# LoopProbe11：循环用实测可用的 cap=1，音频模块引导不再被 `IsLoaded` 否决

v10 同时给出两条硬事实（`avc-loop-psv-capture-v10/`）：

1. **黑屏 = 预览计划用了 cap=2。** `CASE begin case=PREVIEW cap=2` → 首帧 `DECODE rc=0x80620002` → 0 输出 → `verdict=FAIL`，
   循环立刻退出；同一次运行的 A 组（cap=1）正常解出 575 帧。也就是说这条未公开返回码把**双输出缓冲配置**在首帧就拒了
   （与 v8 的 B 组完全同一个码），而 v8 A 组 cap=1 实测 PASS（1535=1535，normal 1533 + Stop 尾帧 2）。
2. **没有声音 ≠ 音频口坏。** `AUDIO open rc=7`、`AUDIO setconfig rc=0` 都成功；失败在
   `AUDIO aac-open result=6 stage=2 native=0x805A1000`，`stage=2` 即 `NATIVE_AAC_STAGE_MODULE_CHECK`
   （`native_aac.h:92`）：`sceSysmoduleIsLoaded(SCE_SYSMODULE_AUDIOCODEC=0x0037)` 返回 `0x805A1000` INVALID_VALUE，
   旧实现把“非 0 且非 UNLOADED”当致命，**`sceAudiodecInitLibrary` 从未被执行**（`init_error=0 create_error=0`）。
   这与 v2 的 AVCDEC `0x54` 事件是同一类错误：**不能用模块查询当前置门，真实 init 才是权威**。

## v11 改动

- `avc_probe_main.c`：预览计划输出缓冲 **2 → 1**（实机证明可用），注释写死上述两条实机事实；其余计划字段与全部测量参数不动。
- `native_aac.c` 的 `ensure_audio_module`：`IsLoaded rc==0` 仍为借用、`rc==UNLOADED` 仍为“Load 成功才持有引用”；
  **其它负值**改为只尝试一次 `sceSysmoduleLoadModule` 并把两个真实 rc 都记入日志；Load 成功记 owned reference，
  Load 也失败则**继续调用 `sceAudiodecInitLibrary`**，以其真实 rc 为权威，并记 `module_ref_held=0 module_ref_unknown=1`。
  **绝不 Unload、绝不声称未取得的引用**；Term 配对、delete 顺序与解码侧校验不变。
  （子代理另加了 `psp2/kernel/clib.h` 的 `sceClibPrintf` 控制台诊断——真实 SDK API、属 GO 之外的额外范围，父侧复核后接受并在此记录。）
- builder：`PROBE_NAME/PROBE_VPK_NAME` 升 v11；`libSceSysmodule_stub.a` **本来就在链接列表里**，未重复添加（子代理纠正了父前提）。

## 生产侧同步核验（`native_aac.c` 是生产也用的模块）

- `build/vita-aot-game/switch-1.4-v146`：**418 units、archive rc0**；`production-native-v146`、`diagnostic-scene-v146` **两个链接都 rc0**；
  GAMELIB_ID 仍 `7a0d2ff5f685605a`，ABI 检查 418/418/418，诊断场景必需符号齐全、无 strong undefined。
- 生产 ELF：159,963,536 B，SHA `c99b317271648acaf101666f5fbb8f479cb2df9ddbcc3aef29e378629a1ef038`（因本模块改动而变）。
- 诊断场景 ELF SHA 仍是 **`25cfc5422c02553817cd94ead0b0cdd0c74c235ddc628aa1e7617fd1cf774677`**，与 v145 **逐字节相同**：
  说明该场景不含 `native_aac`，已验收图形路线的二进制未被本次改动触碰。
- 这只是**构建与链接检查**，不是设备或功能验收。

## 交付与看什么

- 程序：`build/vita-vpk/avc-loop-probe-v11/MHGU-AVC-LoopProbe11.vpk`；**资源包不变**。日志：**`ux0:/data/mhxx/avc-abi-probe-v11.log`**。
- 先看：`AUDIO aac-open`（期望不再是 stage=2；若仍失败会给出 stage 与真实 native）、`AUDIO au-done ... source_delta_us=`、
  前 8 帧的 `audio_output/video_decode/present` 耗时、`PREVIEW clip-complete`，以及之后的 A 组 `MEASURE verdict`。
- 探针构建：8 TU 全部 rc0、零 warning；LSP 无错误（保留既有 auxiliary 提示：`native_aac.c` 的 malloc/free 所有权提示与 `O_WRONLY` 拼写提示）。
- **不是**画面/声音/流畅/同步/排空/CG/菜单/可玩首版验收。

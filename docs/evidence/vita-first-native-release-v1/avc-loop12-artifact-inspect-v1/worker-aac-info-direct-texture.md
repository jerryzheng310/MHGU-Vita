## Result
v12 代码已按要求改完：AAC 在 Create 阶段只断言 `wordLength`/`maxEsSize`/`maxPcmSize`，`SceAudiodecInfoAac` 五字段改为记录进 `NativeAacStatus.info_at_create` 并打一条非致命日志，流一致性检查移到 Decode 之后且只对“冲突的非零值”失败；present 新增对 caller payload 以 `SCE_GXM_MEMORY_ATTRIB_READ` 映射一次、直接建 LINEAR_STRIDED 纹理的零拷贝路径，原拷贝路径保留为带真实 rc 的显式回落，并把 present 拆成 copy/draw/finish/latch 四段计时；main 只改 v12 版本串/日志路径与相关注释，builder 升到 v12。未编译、未跑构建/测试、未用 git，仅做代码修改与只读检查。

## 改动清单（每文件 hunk 次数）

| 文件 | 逻辑变更集 | hunk 数 |
|---|---|---|
| `src/platform/vita/native_aac.h` | 新增 `NativeAacInfoSnapshot` 与 `info_at_create` 字段（纯 additive），补充 create/decode 阶段说明与 decode 契约 | 5 |
| `src/platform/vita/native_aac.c` | Create 后校验收窄；新增 snapshot 记录+日志；Decode 后冲突检查+日志 | 4 |
| `src/platform/vita/avc_probe_video.h` | present/shutdown 直接纹理路径与映射生命周期的文档修正（无 API 变化） | 4 |
| `src/platform/vita/avc_probe_video.c` | 直接纹理零拷贝路径 + 显式回落 + 四段计时 + shutdown 解映射 | 17 |
| `src/platform/vita/avc_probe_main.c` | v12 版本串/日志路径、present 直接路径相关注释与 `present_source` 字段修正（无逻辑接线变化） | 6 |
| `tools/vita/build_avc_probe.py` | builder 名称/VPK 名升 v12 | 1 |

## 关键片段

**`native_aac.c:320-332`（Create 只保留正当的 create-time 输出）**
```c
static int created_decoder_supported(const NativeAac *aac)
{
    if (aac->ctrl.maxEsSize > NATIVE_AAC_MAX_ES_BYTES) {
        return 0;
    }
    if (aac->ctrl.maxPcmSize > NATIVE_AAC_MAX_PCM_BYTES) {
        return 0;
    }
    if (aac->ctrl.wordLength != (SceUInt32)NATIVE_AAC_WORD_LENGTH) {
        return 0;
    }
    return 1;
}
```

**`native_aac.c:338-356`（Decode 后只对冲突非零值失败；0 = 未报告）**
```c
static int decoded_info_conflicts(const SceAudiodecInfoAac *info)
{
    if (info->isAdts != 0u && info->isAdts != 1u) {
        return 1;
    }
    if (info->ch != 0u && info->ch != NATIVE_AAC_CHANNELS) {
        return 1;
    }
    if (info->samplingRate != 0u &&
        info->samplingRate != NATIVE_AAC_SAMPLING_RATE) {
        return 1;
    }
    if (info->isSbr != 0u) {
        return 1;
    }
    return 0;
}
```

**`native_aac.c:488-507`（Create 后观察并如实记录，非致命）**
```c
    /* v12: observe, record and log the post-Create SceAudiodecInfoAac words.
     * Non-fatal by construction: see created_decoder_supported() above. ... */
    snapshot_info_at_create(status, aac);
    sceClibPrintf("native_aac create-info stage=CREATE_DECODER fatal=0 "
                  "role=observed_post_create create_error=0 "
                  "post_create_size=0x%08X post_create_isAdts=%u "
                  ...
                  "declared_isSbr=0\n", ...);
```

**`native_aac.h:137-143, 165`**
```c
typedef struct NativeAacInfoSnapshot {
    uint32_t size;
    uint32_t is_adts;
    uint32_t channels;
    uint32_t sampling_rate;
    uint32_t is_sbr;
    int valid; /* 1 only when Create returned 0 and the words were read back */
} NativeAacInfoSnapshot;
...
    NativeAacInfoSnapshot info_at_create; /* v12 additive; see above */
```

**`avc_probe_video.c:469-475, 488-506`（页对齐前置条件 + 只映射一次 + 真实 rc 回落）**
```c
    if (payload == NULL ||
        ((uintptr_t)payload & (uintptr_t)(AVC_PREVIEW_MAP_GRANULE - 1u)) != 0u ||
        (bytes & (AVC_PREVIEW_MAP_GRANULE - 1u)) != 0u) {
        return AVC_PREVIEW_DIRECT_ALIGN;
    }
    ...
        rc = sceGxmMapMemory((void *)payload, (SceSize)bytes,
                             SCE_GXM_MEMORY_ATTRIB_READ);
        ...
        if (rc != 0) {
            if (out_rc != NULL) {
                *out_rc = rc;
            }
            return AVC_PREVIEW_DIRECT_MAP_FAILED;
        }
```

**`avc_probe_video.c:585-592`（同一帧只用一条路径：direct 只替代 V1_STRIDED）**
```c
        } else if (g_video.frame_direct &&
                   tex_mode == AVC_PREVIEW_TEX_V1_STRIDED) {
            tex = &g_video.direct_tex;
            tex_data = g_video.direct_tex_payload;
            need_init = 0;
            prebuilt_direct = 1;
        }
```

**`avc_probe_video.c:840-846`（finish 段计时）**
```c
    finish_t0 = avc_now_us();
    sceGxmFinish(g_video.ctx);
    finish_t1 = avc_now_us();
    if (finish_t0 >= 0 && finish_t1 >= finish_t0) {
        g_video.scene_finish_us += (uint64_t)(finish_t1 - finish_t0);
    }
```

**`avc_probe_video.c:1702-1731`（每帧日志 path/reason/真实 rc）**
```c
    if (want_direct && direct_reason == (int)AVC_PREVIEW_DIRECT_READY) {
        ...
        avc_vlog("PLAY frame-path frame_next=%u path=direct_texture "
                 "payload=0x%08X bytes=%u gpu_map=READ staging_copy_bytes=0", ...);
    } else {
        path = "copied_staging";
        ...
            avc_vlog("PLAY frame-path frame_next=%u path=copied_staging "
                     "reason=%s rc=0x%08X sdk_rc_valid=%d "
                     "payload=0x%08X bytes=%u direct_failed=1", ...);
        memcpy(g_video.staging.base, rgba, (size_t)bytes);
    }
```

**`avc_probe_video.c:1587-1598, 1625-1632`（前 8 帧逐帧、每 64 帧、循环末汇总）**
```c
static void avc_seg_log(uint32_t frame_no, const char *path, int clock_ok)
{
    if (frame_no <= 8u || (frame_no % 64u) == 0u) {
        avc_vlog("PLAY present-segments frame=%u path=%s copy_us=%llu "
                 "draw_us=%llu finish_us=%llu latch_us=%llu total_us=%llu "
                 "clock_valid=%d", ...);
    }
    ...
}
static void avc_seg_summary(const char *why) { ... "PLAY present-segments-summary why=%s ..." }
```

**`avc_probe_video.c:1887-1910`（唯一解映射点；真实 rc，失败记为 retained）**
```c
    for (i = 0u; i < g_direct_map_count; i++) {
        int rc;

        rc = sceGxmUnmapMemory((void *)g_direct_maps[i].payload);
        avc_vlog("PLAY direct-unmap index=%u payload=0x%08X bytes=%u "
                 "rc=0x%08X retained=%d", ...);
        ...
    }
```

**`avc_probe_main.c:106, 1337, 2568`**
```c
#define PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v12.log"
            vrc = avc_probe_video_present(slot->payload, PROBE_FRAME_BYTES);
    log_printf("PROBE mhgu-avc-abi-probe-v12 started\n");
```

**`tools/vita/build_avc_probe.py:66-67`**
```python
PROBE_NAME = "mhgu-avc-abi-probe-v12"
PROBE_VPK_NAME = "MHGU-AVC-LoopProbe12.vpk"
```

## 逐条验收自评
1. **AAC 错阶段校验**：Create 后只剩 `maxEsSize <= 1536`、`maxPcmSize <= 8192`、`wordLength == 16` 三项（`native_aac.c:320-332`）；`SceAudiodecInfoAac` 在 Create 时只被 `snapshot_info_at_create()` 观察并打一条 `fatal=0 role=observed_post_create` 日志（`native_aac.c:488-507`）；五字段快照为 additive 字段（`native_aac.h:137-143,165`）；一致性检查移到 Decode 后（`native_aac.c:600-620`），`decoded_info_conflicts()` 只在字段非零且与声明配置（isAdts=1, ch=2, 48000, isSbr=0）不同时失败，0 视为“未报告”。所有权、Term 配对、Delete 顺序、ES/PCM 缓冲处理、`result/stage` 枚举均未改动（已逐段重读 `release_locked`/`discard_locked`/open buffer 段与枚举块）。**通过（静态自评）**。
2. **零拷贝直纹理路径**：`avc_direct_texture()` 对 caller payload 做页对齐检查后用 `sceGxmMapMemory(..., SCE_GXM_MEMORY_ATTRIB_READ)` 映射，同一指针/长度命中 `g_direct_maps` 直接复用，纹理 `sceGxmTextureInitLinearStrided` 直接建在该指针上；成功时该帧不执行任何 `memcpy(g_video.staging.base, rgba, ...)`。映射保存在 `g_video` 之外，`avc_probe_video_start()` 的状态清零不会遗忘它；只在 `avc_probe_video_shutdown()` 解映射并记录真实 rc。回落分支对 map/texture-init 失败打印 `rc=0x%08X sdk_rc_valid=1`，本地页对齐/表满打印 `sdk_rc_valid=0`，均带 `direct_failed=1`。每帧用一个 `frame_direct` 标志选定路径，direct 只替代 V1_STRIDED 纹理，因此同一帧不混用。**通过（静态自评）**。
3. **present 拆段计时**：`copy_us`（路径选择/映射/纹理初始化或 2 MiB 拷贝）、`draw_us`（减去 finish 的绘制跨度）、`finish_us`（`sceGxmFinish` 累加）、`latch_us`（`avc_publish`）均在 present 内部测得；前 8 帧逐帧 `PLAY present-segments`，每 64 帧 `PLAY present-segments-64` 汇总，`avc_probe_video_finish()` 的 `avc_seg_summary("loop-finish")` 与 shutdown 的 `avc_seg_summary("shutdown")` 做循环末汇总；时钟失败时 `clock_valid=0` 且不累加、不编造时长。现有 `audio_output_us`/`video_decode_us` 行与所有 present 语义（sceGxmFinish 先于 publish、返回码、front 切换、frame 计数）未变。**通过（静态自评）**。
4. **main/builder**：main 只改 v12 日志路径、v12 started 串、present/direct 相关注释与 `present_source` 字段（`avc_probe_main.c:106,480,1337,2568`）；未改音频、ABC、几何、视口、shader、发布闩锁、生产渲染文件。builder 只改两个名称常量，`PROBE_NAME` 同时决定 ELF/MAP 名（`build_avc_probe.py:66-67,393-394`）。**通过**。
5. **禁止项**：未加音频线程（main/video 无 pthread/线程创建）、未改音频块大小/时钟（`avc_probe_audio.*` 未触碰）、未加探针变体、未改 ABC、未改几何/视口/shader/闩锁、未动禁改文件、未伪造 rc。**通过**。

## 零拷贝路径下“解码器覆盖 GPU 正在读的缓冲”风险如何被现有 Finish 顺序排除
- 每个 present 的绘制都在 `avc_scene_draw()` 内以 `sceGxmFinish(g_video.ctx)` 收尾（`avc_probe_video.c:840-846`）；ladder 的每个变体也各自 Finish（`avc_scene_draw` 同一路径，`avc_probe_video.c:1548` 调用）。因此 direct 纹理的 GPU 采样在该场景结束前已经完成。
- `avc_probe_video_present()` 在 Finish 之后才 `avc_publish(draw)`，并在 publish 成功后才返回（`avc_probe_video.c:1775-1811`）；任何一帧 present 返回时，GPU 对 payload 的读取已经结束。
- 解码器对同一 payload 的下一次写入发生在上层 `decode_call()` 的 `sceAvcdecDecode(&rt->ctrl, au, array)`（`avc_probe_main.c:1489`），而该 payload 的 GPU 读取发生在同一次 AU 的 `process_picture()` → `avc_probe_video_present(slot->payload, ...)`（`avc_probe_main.c:1556,1337`）。下一 AU 的 decode 是下一次 `feed_one()` 迭代（`avc_probe_main.c:2205`），只在本次 `process_picture()`（含 present）返回之后才发生，中间没有别的线程（main/video 无任何线程创建）。
- 预览路径的 `slot_prepare(..., rt->plan->preview ? 0 : 1)` 在 preview 下不做 payload 的 sentinel `memset`（`avc_probe_main.c:1470`），所以 present 期间也没有 CPU 写入该 payload。
结论：Finish 在 present 内部完成、present 返回后才进入下一次 `sceAvcdecDecode`，GPU 读取与解码器写入在时间上严格串行，因此零拷贝路径不存在解码器覆盖 GPU 正在读取缓冲的窗口。

## Evidence
只读检查（未编译、未跑测试、未 git）：
```
$ ls -la build/vita-avc-abi-probe-v12/source-before build/vita-avc-abi-probe-v12/source-before-h
... native_aac.c avc_probe_main.c avc_probe_video.c avc_probe_video.h build_avc_probe.py manifest.json
... source-before-h: native_aac.h manifest.json
$ grep -n "PROBE_LOG_PATH\|PROBE mhgu-avc-abi-probe" src/platform/vita/avc_probe_main.c
106:#define PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v12.log"
2568:    log_printf("PROBE mhgu-avc-abi-probe-v12 started\n");
$ grep -n "sceGxmFinish(g_video.ctx)" src/platform/vita/avc_probe_video.c
844:    sceGxmFinish(g_video.ctx);
1878:    sceGxmFinish(g_video.ctx);   # finish() 自己的 GPU idle
$ grep -n "sceAvcdecDecode(&rt->ctrl, au, array)\|if (process_picture(rt, i, kind, au_index) != 0)\|avc_probe_video_present(slot->payload\|fr = feed_one" src/platform/vita/avc_probe_main.c
1489:        rc = sceAvcdecDecode(&rt->ctrl, au, array);
1556:        if (process_picture(rt, i, kind, au_index) != 0) {
1337:            vrc = avc_probe_video_present(slot->payload, PROBE_FRAME_BYTES);
2205:        fr = feed_one(&rt, store, g_es_buf, i);
$ grep -n "PROBE_NAME\|PROBE_VPK_NAME" tools/vita/build_avc_probe.py
66:PROBE_NAME = "mhgu-avc-abi-probe-v12"
67:PROBE_VPK_NAME = "MHGU-AVC-LoopProbe12.vpk"
```
编辑期语言检查（每次编辑后由编辑工具报告）：`native_aac.h`/`native_aac.c`/`avc_probe_video.h`/`avc_probe_video.c`/`avc_probe_main.c` 最终均为 `C/C++ clean`（无未使用函数/变量告警）。未新增/修改任何测试文件。

## Open questions
none（“映射持有到 shutdown、而 main 在 shutdown 前释放 out0 memblock”是任务指定的设计顺序，已作为残余风险如实记录，不另改 main 的 cleanup 顺序）。
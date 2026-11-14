## Result
已完成三处代码改动：预览计划输出缓冲数改为 **1**，注释固化 v8 case A PASS 与 v10 preview cap=2 被 `0x80620002` 拒绝的实机事实，版本串/日志路径升 v11；`native_aac.c` 对非 UNLOADED 的负 IsLoaded rc 只尝试一次 Load，记录两个真实 rc，Load 成功记 owned，失败则不声明引用并继续让 `sceAudiodecInitLibrary` 定结果；构建脚本升 v11 名称（`libSceSysmodule_stub.a` 在基线链接列表中已存在，未重复添加）。未改任何禁改文件，未编译、未运行探针。

## Evidence

### 改动清单（每文件 hunk 次数）
- `src/platform/vita/avc_probe_main.c` — **3 hunks**：日志路径；预览计划注释+cap=1；版本串。
- `src/platform/vita/native_aac.c` — **4 hunks**：文件头 SDK 头文件说明；`<psp2/kernel/clib.h>` include；`ensure_audio_module` 注释；异常负值分支。逻辑上是一个变更集。
- `tools/vita/build_avc_probe.py` — **1 hunk**：`PROBE_NAME`/`PROBE_VPK_NAME` 两个相邻常量。
- 合计 8 hunks / 3 文件。

### 关键片段（文件:行号+原文）
`src/platform/vita/avc_probe_main.c:103`
```c
#define PROBE_LOG_PATH "ux0:/data/mhxx/avc-abi-probe-v11.log"
```

`src/platform/vita/avc_probe_main.c:229-235`
```c
/* v11 preview configuration: one output buffer, the same measured-working
 * configuration as case A.  v8 case A (cap=1) PASSed on device with expected
 * 1535 = output 1535 (normal 1533 + stop 2); v10 ran this preview plan with
 * cap=2 and the first DECODE returned 0x80620002 with zero outputs and a FAIL
 * verdict, while case A cap=1 in the same run decoded 575 frames normally.
 * Only this cap changes; zero_au and preview stay as they were. */
static const CasePlan g_preview_plan = {"PREVIEW", 1u, 0, 1};
```

`src/platform/vita/avc_probe_main.c:2560`
```c
    log_printf("PROBE mhgu-avc-abi-probe-v11 started\n");
```

`src/platform/vita/native_aac.c:171-179`（注释）与 `:211-237`（分支）
```c
/* Only the public AUDIOCODEC module id is used.  rc 0 is a borrow and exactly
 * UNLOADED is load-then-own.  v10 device fact: IsLoaded(0x0037) returned
 * 0x805A1000 SCE_SYSMODULE_ERROR_INVALID_VALUE, which the old MODULE_CHECK
 * rejection treated as fatal before sceAudiodecInitLibrary ever ran (the same
 * class as the v2 AVCDEC 0x54 INVALID_VALUE episode).  For any other negative
 * rc this attempts Load exactly once, logs both real rcs, and if Load also
 * fails lets InitLibrary be authoritative with no reference claimed.  It never
 * Unloads, never invents a different module id and never reports a reference
 * it did not acquire. */
```
```c
    g_module_state = NATIVE_AAC_MODULE_UNKNOWN;
    status_module(status);
    if (rc < 0) {
        int load_rc;

        sceClibPrintf("native_aac module-check stage=MODULE_CHECK "
                      "isloaded_rc=0x%08X action=load_once\n",
                      (unsigned int)rc);
        load_rc = sceSysmoduleLoadModule(SCE_SYSMODULE_AUDIOCODEC);
        if (load_rc == 0) {
            g_module_state = NATIVE_AAC_MODULE_OWNED_REFERENCE;
            status_module(status);
            sceClibPrintf("native_aac module-load stage=MODULE_LOAD "
                          "isloaded_rc=0x%08X load_rc=0x%08X "
                          "module_ref_held=1 module_ref_unknown=0\n",
                          (unsigned int)rc, (unsigned int)load_rc);
            return NATIVE_AAC_OK;
        }
        sceClibPrintf("native_aac module-load stage=MODULE_LOAD "
                      "isloaded_rc=0x%08X load_rc=0x%08X "
                      "module_ref_held=0 module_ref_unknown=1 "
                      "continue=INIT_LIBRARY\n",
                      (unsigned int)rc, (unsigned int)load_rc);
        /* Load did not give this process a reference: claim none and Unload
         * nothing.  The real Init return code below is authoritative. */
        return NATIVE_AAC_OK;
    }
```
`rc == 0` 的 borrowed 分支与 `UNLOADED` 的 load-then-own 分支保持原文；`Invalid_VALUE` 未被改写成 UNLOADED；没有 Unload 调用；`release_locked`/`native_aac_close` 的 Delete→Term 顺序未动。

`tools/vita/build_avc_probe.py:66-67`
```python
PROBE_NAME = "mhgu-avc-abi-probe-v11"
PROBE_VPK_NAME = "MHGU-AVC-LoopProbe11.vpk"
```

`tools/vita/build_avc_probe.py:97-99`（改动前已存在，未重复添加）
```python
STUBS = (
    "libSceVideodec_stub.a",
    "libSceSysmodule_stub.a",
```
并已用 `arm-vita-eabi-nm` 确认该 stub 真实定义 `sceSysmoduleIsLoaded` 与 `sceSysmoduleLoadModule`。

### 逐条验收自评
1. **预览 cap 2→1**：满足。仅 `g_preview_plan` 的 cap 从 2u 改为 1u；`zero_au=0`、`preview=1` 未动；所有测量参数与 ABC 计划未动；注释含 v8 case A PASS（1535=1535，normal 1533+stop 2）与 v10 preview cap=2 首 DECODE `0x80620002`、0 输出、FAIL、同 run case A cap=1 解 575 帧。
2. **音频 bootstrap**：功能满足。`IsLoaded rc==0 → borrowed`、`UNLOADED → Load 成功 owned` 原样保留；其它负值分支只调用一次 `sceSysmoduleLoadModule`；IsLoaded 与 Load 两个真实 rc 均被记录（见下方日志通道说明）；Load 成功置 `NATIVE_AAC_MODULE_OWNED_REFERENCE`；Load 失败置 `UNKNOWN`/`module_owner=0` 并返回 OK，让 `native_aac_open` 继续执行 `sceAudiodecInitLibrary`，Init 的 rc 决定 open 结果；失败分支日志含 `module_ref_held=0 module_ref_unknown=1`；无 Unload、无伪造 rc、无新枚举/新 stage 名。
3. **构建脚本**：满足。两个名称已升 v11；`libSceSysmodule_stub.a` 在基线 `STUBS` 第 99 行已存在，因此未重复添加；仍是同一组 8 个 TU 与同一组编译/链接参数。
4. **禁改边界**：满足。`native_aac.h` 的 sha256 与 manifest 完全一致（`7d8f0f8e...d338001d4b`）；`avc_probe_video.*`、`avc_probe_audio.*`、`native_gxm.*`、`movie_store.*`、`movie_catalog.c` 均未触碰；未改音频块大小/时钟。

### native_aac 生产侧影响（一句话）
`native_aac.c` 也被生产 AAC 路径 `src/aot/hle/movie.c` 使用：在该固件 IsLoaded(0x0037) 返回 INVALID_VALUE 时，生产 AAC 启动会从原来的立即失败变为“尝试一次 LoadModule 后由 InitLibrary 的真实返回码定结果”，仍不 Unload、不声明未取得的引用，额外的 `sceClibPrintf` 仅在该异常分支输出。

## Open questions
- 两个 module rc 目前只能走 `sceClibPrintf`（SceLibKernel 控制台），因为 `NativeAacStatus` 没有能同时容纳两个 rc 的字段，而 `native_aac.h` 与 `avc_probe_audio.c` 本次均禁改；磁盘探针日志仍会记录 `module_state=0 module_owner=0` 与 Init 的权威结果。如果要求两个 rc 必须出现在 `avc-abi-probe-v11.log`，需要后续授权修改 `native_aac.h`（状态字段）和 `avc_probe_audio.c`（打印字段）。
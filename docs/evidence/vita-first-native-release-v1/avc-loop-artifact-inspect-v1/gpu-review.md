## Review

- Correct（证据均指 `src/platform/vita/avc_probe_video.c`，除非另注）
  1. 上传与所有权：`present` 只把调用者 `rgba` memcpy 进自有 staging（:797），`bytes` 必须等于 2088960（:792）；staging 为 USER_RW_UNCACHE、正好 510 页（:457，2,088,960B），GXM map 仅 READ；上一次 present 已 `sceGxmFinish`（:860）后才覆盖。decoder payload（main 侧 USER_MAIN_PHYCONT_NC_RW、pitch960/RGBA8888 由 meta 检查把关）仅作 CPU 源，从不 map/不交给 GXM。
  2. Draw：bound programs → reserveVertex/writeMVP16 → reserveFragment/writeTint4 → stream → texture → 唯一 `sceGxmDraw`（:803-849）；无 `sceGxmSet*DefaultUniformBuffer`、无白纹理；`in_pos/in_uv` 的 regIndex 与 tex unit 全由 GXP 查询（:617-664），与 v64 已验收 `gxm_scene.c:2100-2140` 同型。
  3. 几何/朝向：viewport (480,480,272,272,.5,.5)（:814）与已验收 `gxm_scene.c:3169` 一致，SDK 原型确认为 offset+scale。设备事实 `y_win=272+272*clip_y`、window row0=面板顶行（`gxm_scene.c:4224-4225`、1843），故 clip y=−540/544→屏行2且 v=0，+540/544→屏行542且 v=540/544，画面正立；源行 0..539→屏 2..541，上下各 2px 黑边（若真机整体偏 2 行，才需改成 2/544..542/544）。
  4. 呈现/卸载：finish→NEXTFRAME（:290）→WaitSetFrameBuf→Get(IMMEDIATE)；一次 vblank 重查仍不符即 local refusal（:280-341），与 `gxm_scene.c:3285-3355` 同型，不重发 SetFrameBuf；front 仅在 latch 成功后才切换（:868）。shutdown 只记录真实 uid/mapped（:944+），无 unmap/free、无“已完全释放”措辞；start 有 `started` 守卫，不每 loop 重 init。
  5. ngx 配置与 `gxm_scene.c:3695-3710` 逐字段相同（HOST 0x1000 USER_RW、四 ring UNCACHE、attrs R|W、PB 1MiB）。工作树 diff 未见 native_gxm.c / gxm_scene.c / native_mutex.c / aot_main.c / debug_ui_gxp.h 改动（SHA 以 summary.json 为准）。

- Fixed: 无（只读，未改文件）。
- Finding:
  - P2 `avc_probe_video.h:19-20` “this run confirms the byte order visually” 预写了未发生的验收结论，与本轮“byteorder 需画面判”冲突；最小修：改为 “lets the user judge the byte order visually”。
  - P2 `avc_probe_video.c:187`（经 `avc_fail`:143 记录）把 GetBase rc0/base=NULL 这一本地拒绝以 −1 打印成 `rc=0xFFFFFFFF`，形同伪造 SDK code；最小修：该分支走 local refusal（:147）不报 rc。:199/:222 同型但当前不可达。
  - P2 `avc_probe_video.c:131-135` 回调后空循环无副作用，删除即可。
  - 说明（非缺陷）：ABGR 选型（:693）与公开 client 一致且日志已写 `visually_confirmed=0`；本机 byte order 只能由真机画面判，不建议据未测改代码。
- Merge verdict: OK with notes（无 P0/P1；P2 可最小修）。无需额外测试命令；需父会话完成 6TU/link 后由真机确认 byte order、2px 边与循环画面。
## Result
已按 freshGO 仅改 `src/platform/vita/gxm_scene.c:2946` 一处：copy 失败日志删除 `scene continues`，保留真实 rc/pending、`no sample read`、`fill marker unchanged`；行为未改，一次 edit 成功。改前 SHA 与 manifest 的 `3ef6e049…8db9` 一致；改后 SHA256 `40cf02e0a546a7ff973a31b2e00a44726a0acc932ae130dd04ab66b26bf8864f`。未构建、未测试、未上硬件。

## Evidence
1. pass — EndScene 3097→Finish 3104→calib 3117→SetFrameBuf 3128；Fill 2868（FF00FF00/RAW32/896,0/32x32/stride3840），每帧调用 4078；finish≠0 2881-2888 返回且 pending 保留。
2. pass — 0/60 门 2902；sentinel 2930-2932 仅写 4KB probe（206/3663）；Copy 2934-2938（32x32、stride3840→128）；读 2959 共 1024 words，仅双 rc=0；x896..927 与旧窗 0..7/476..483/952..959 无交。
3. pass — fill 错 finish0 2890-2895 仅 disable；copy 错 2943-2957 不读不写 colour；finish 错 2881/2949 返回前不发布。
4. pass — 与 before-fix 快照 diff 仅本行替换及 v60 新增（注释/flag/sky 快照/helper/调用/初始化）；旧 probe/handoff/retention/资产/Shader/相机/State 无删改。
5. pass — 快照 2478-2508 在 2450/2455/2465/2470 upload16/4 bind 后、2509 stream/2528 Draw 前；memcpy 2489-2490、getter 2481-2484 仅 0/60，0 值只记录不拒。
6. pass — aot_main.c:1,184-187 v60+CALIBRATION ONLY；gxm_scene.c:163-179 v60 calibration only。
SDK gxm.h:1895-1898 原型与 Fill/Copy/Finish 调用一致。aot_main.c/gxm_scene.h hash 未变。edit 工具 impact 仅提示检查 aot_main.c，未编译确认。其他问题：无。

## Open questions
none.
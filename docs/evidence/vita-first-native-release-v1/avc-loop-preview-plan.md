# AVC 探针补充：真实视频循环显示

用户最新要求：**“这是什么？编码器解码测试吗？资源包是不是某个视频资源，你设置个循环播放我看看，日志探针测试照旧”**。

本包测试的是 PSV 硬件 AVC 解码，不是端上编码。素材为原版 movie05 的完整离线转换流与时间索引，1535视频 AU；
compatibility 视频曾有损编码，音频流逐包保留。不是测试色块，也不是完整游戏资源包。

## 范围

- 先保留原 A/B/C 三组缓冲／排空日志测量，原参数、expected、计数、guard、PTS gate不改。
- 测量安全清理后，另进 `PLAY` 循环显示真实解码帧；START 退出。
- 暂不输出声音，不宣称音画同步、原版开场／菜单或游戏流程验收。
- 原 probe01 实机只到 store LOCAL_FORMAT，未运行任何 AVC；已另修 native ASC 的 profile+1 漏项，资源 ZIP 不变。

## 显示路径

复用只读 native_gxm/native_mutex provider 与本项目 debug_ui_gxp.h，新增独立 presenter；不改原 aot_main/gxm_scene/provider。
硬件 AVC RGBA → 原字节 memcpy 到自有 GXM-mapped UNCACHED staging → 原生 GXM 纹理绘制。
memcpy只是上传，不做CPU解码、CSC、缩放或软件渲染。GPU finish 后才覆盖 staging；解码 buffer 不直接借给 GPU。
两张各2MiB的真实CDRAM scanout，按已验收 finish/publish/wait/latch 协议；每 draw fresh V/F 默认uniform reservation pair。
viewport使用已验收参数480/480/272/272，源960×540在960×544中保留上下各2px，不猜UV反转。

像素格式优先参考公开硬件客户端 RGBA0→GXM ABGR 的实际用法，仍需用户画面确认，不以名称等价假定已证。
完整解码／Stop尾帧后按原片clipEnd重复；若native PTS未证，只能明确标为preview来源时间轴节拍，不冒称精准同步。
原三组测量失败不能被显示分支清除为PASS；任何Native/GPU安全错误停止，不显示假帧或自制菜单。
当前LCD所持scanout若无法证明安全撤回，则显式持有真实owner至processExit，不提前free或虚称全部释放。

沿用既有 `probe-avc-v1` 资源子树与 ZIP；日志版本v2，不覆盖用户v1日志。

# 原片时钟与中间容器时钟

`movies-remaining-bake-v2`在movie02真实失败：prepared中间MP4报告60.160146秒，原片报告60.160160秒。
当时源／prepared可呈现PTS、呈现区间、audio timebase与duration_ts已严格通过，逐AAC payload比较尚未执行。
不按“差14微秒”容差接收，也不改原片时长。

最终PSV读取elementary流与原生索引，不读取此中间MP4。权威clipDuration保留源容器／源音频值；
prepared容器值只作中间记录，不能覆盖原片EOS。保留全部呈现PTS与音频逐包SHA／时基／duration强检查，
preparedContainerIntermediateOnly与sourceClipEndAuthoritative显式标记；container相等字段按实际布尔值，不再硬写True。

该编辑工具partial（7 hunk生效、1个冗余nested标记未匹配）已停止。父在`clock-partial-review-v1`核对所有helper不变、
必须的顶层标记与原clip公式存在，接受当前盘面，不补写、不回滚、不将partial改判为完整工具成功。
父授权movie02的全新v3目录构建，不复用旧失败输出；runtime EOS/末帧保持尚未实现，不能称播放通过。

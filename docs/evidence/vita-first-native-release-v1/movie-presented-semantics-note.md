# 编码包与呈现帧的校验语义

movie01兼容编码v2真实失败保留：3153 encoded packets中有1个`_D_`（PTS3152000）；其余3152个PTS与prepared精确一致。
本机`/usr/include/libavcodec/packet.h:652-657`明确`AV_PKT_FLAG_DISCARD`用于维持解码状态、解码后不应输出。
因此“每个encoded packet都必须成为重新编码后的呈现帧”是错误检查假设，不应补造一帧或用‘差1’容差掩盖。

父已保存v2时实际脚本／hash／mtime，授权一次修改：encoded／presented／discarded分别记录；仅源非D呈现PTS与
prepared全量严格匹配；prepared D/C、源corrupt、缺flags仍拒绝；音频逐packet PTS／duration／SHA不变。
源track原duration仍保存，prepared短视频track只对应真实呈现区间；clip总时长单独保留原audio/container，
要求runtime在视频EOS后保持末帧到clip结束，**尚未实现，不称硬件播放通过**。

v3用全新输出重跑，不复用或改判v2。子代理私自运行了只读helper校验并删除pyc，违反禁止执行／删除的契约；
原报告保留，不将其写成合规过程，父正式v3才是构建结果。

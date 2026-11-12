# 兼容编码首跑的命令参数缺陷

`movie01-compat-prepare-v1`真实退出4：`PACKET_FIELDS`少了singleton tuple的逗号，`*PACKET_FIELDS`展开为单个字符，
ffprobe在source-packets阶段真实退出1（`No match for section p`）。未进入ffmpeg编码；不是原片损坏或硬件解码失败。

已保存当时实际源码／SHA／mtime与失败partial。父fresh GO只加一个逗号，不改编码、时间戳、音频或验证标准。
父授权新`movie01-compat-prepare-v2`及全新`movie01-compatible-v2`输出；不改判v1、不复用失败输出、不自动重试。

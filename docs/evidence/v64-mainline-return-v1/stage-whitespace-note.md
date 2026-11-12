# 文档暂存检查范围更正

`build/vita-mainline-return-v1/docs-stage-check-v1`失败：全暂存`git diff --check`发现
实机capture正式命令原始`stdout.bin`末尾一个空行（输出最后一项本来带换行，再由print输出）。
原日志／stdout保持实际字节，不裁剪、不重写，不将该失败改判。

父授权v2新运行：精确范围仍核对全部暂存路径；Markdown的whitespace gate检查全部暂存`*.md`，
不对保留原样的工具二进制stdout要求源码排版。此前活动文档链接、历史正文原字节、源码未动检查均已独立通过。
本项不是编译／链接／设备失败，也不表示原始输出已经通过全暂存whitespace检查。

# 主线续接：从已验收 CG 后端回到原游戏

## 当前停点

独立 movie05 CG 音画播放已获用户确认，技术基线见 [原片 CG 播放](native-movie-playback.md)。本轮 AVC 专项结束，不再逐函数发探针；Scene64 原龙／地图／天空仍是已验收图形基线。

主线仍使用 `references/MHGURecomp` 的静态 AOT、Switch 语义、直接转换文件与原生 GXM。不恢复 RomFS，不把独立播放器或自制菜单当作原游戏流程。

## 下一项：原 movie::Decoder 视频输出接缝

`src/aot/hle/movie.c` 当前只有 AAC polling 子集：

- Configure 对 `media->video` 返回不支持；仅音频配置会打开 `NativeAac`。
- Start／Send／AcquireOutput／GetOutputBuffer 只维护 AAC 输入与 guest PCM 输出；Send 仍只接受 flags=0。
- 输出格式当前为 PCM，没有真实视频输出 metadata／lease／EOS 接缝。

优先核对匹配 subsdk0／SDK 的视频 OutputBuffer、MediaData 键值、stride／crop／色彩格式、生命周期及原调用方需求；不能把 PC runtime 自填的 color-format=21 当作原 SDK 事实，不能把 native RGBA 地址或 Vita UID写进 guest Buffer。

可复用既有 19 槽 AAPCS、guest span 校验、真实 `_Znwj/_ZdlPv`、Buffer 字段和 pending-owner 清理。原生侧抽取已验收 AVC 的容量/句柄、cap1 四槽显示队列与 GXM 呈现，不带 ABC／CONTENT 长测量入口；音频复用 native AAC 与真实输出机能，但必须按游戏实际音频协议接线，不直接把独立播放器自开 store 的线程当 guest API。

## 正常交付节点

原版开场 CG → 原版可操作菜单（BGM／按键音效），然后选档 → 建角 → 进村。独立单片验收不把这五项自动标记完成。

运行日志每次启动先删除上次文件，再新建本次日志；一次启动只初始化一次，不能每行重复删除。当前修正覆盖 CG 参考入口与 AOT／trace，宿主构建记录保持独立运行目录。

本轮旧 AVC 包／中间产物／审查日志在结论提交后按父会话精确清单清理；保留当前可用包、纯资源、最小验收原始日志与摘要、公开 ABI 依据、Scene64、用户原件和现存 WIP。历史只在工作树退出，不改写 Git。

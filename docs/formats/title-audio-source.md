# 原版标题音频：输入身份与未完成项

MHGU 1.4.0 的 `nativeNX/loc/arc/title.arc` 中，使用原二进制类名和 `(crc32(name) ^ 0xffffffff) & 0x7fffffff` 核对：`0x79c47b59 rSoundSourceADPCM`（70 条，解压后总计 2,084,592 字节），`0x15d782fb rSoundBank`（2，`SBKR` v4），`0x1bcc4966 rSoundRequest`（2，`SRQR` v5），`0x167dbbff rSoundStreamRequest`（1，`STQR` v8）；另有任务、随从、脚本三类。`menu_cursor_1` 来自原 ADPCM 成员。不能根据文件名改绑按钮声，原音频事件和 bank/request 语义仍由游戏决定。

散文件 `nativeNX/sound/bgm/title/wav/bgm_title.opus` 为 783,768 字节，SHA-256 `ed79aa5d55b5316dfed5b948557d21af9dc4d070d675be20ce37039c4a7190a0`。不是 Ogg Opus：外层 `+0x1c` 指 `0x30` 的 `0x80000001` 头；`+0x39` 为双声道，`+0x3c` 为 48 kHz。`0x50` 的 `0x80000004` data 头后，`0x58` 起逐包为大端 u32 长度、4 字节另字段和原 Opus 包。实测 3160 个包全封闭，TOC config 31、单帧（960 样本/帧，对应 3,033,600 编码样本）。未确认另字段、preskip 和循环点，不能把样本总量当作有效播放时长，或按猜测的 offset 衔接循环。

证据：`build/native-title-v243/evidence/title-audio-source-identities/`。现有 `audout:u` 的真实 AudioOut 不能证明标题 BGM/音效已经接通；此记录不含解码或播放验收。

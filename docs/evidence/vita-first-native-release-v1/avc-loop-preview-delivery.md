# LoopProbe02：三组日志测量＋真实 movie05 循环画面

用户要求在原日志探针之外循环播放所带真实视频。已另修 native store 的 ADTS profile→AOT 漏 +1；资源不改，不重编码。

- 程序：`build/vita-vpk/avc-loop-probe-v2/MHGU-AVC-LoopProbe02.vpk`。
- **继续使用原资源 ZIP**：`build/vita-first-native-release-v1/avc-abi-probe-assets-v1/MHGU-AVC-ABI-Probe01-Resources.zip`。
  若已解压，无需重传；最终根仍是 `ux0:/data/mhxx/data/native/probe-avc-v1/`。
- 日志：**`ux0:/data/mhxx/avc-abi-probe-v2.log`**。不覆盖 v1；同名 v2 旧日志存在时先复制／改名保留。

安装 VPK（TITLE_ID仍MHGU00071，会覆盖当前同ID程序，不删数据），启动一次。
先黑屏执行原 A/B/C 三组日志测试；在无 Native/GPU 安全错误、清理完成后，进入原片 movie05 的循环画面。
**START退出循环；目前无声音。** 若提前退出或没有画面，保留并回传 v2 日志；不要据此猜测程序到了哪一阶段。

原矩阵 expected／guard／完整PTS多重集／Stop预算未改；循环分支独立计数，不把失败清零为PASS。
真实HW AVC RGBA通过原字节 memcpy上传到GXM-mapped UNCACHED staging，GPU绘制；不是CPU解码／CSC／缩放或假视频。
源960×540在960×544中上下各2px，按真实source时间轴与绝对deadline节拍，含原clipEnd保持／真实Stop尾帧；
未知native tag的排序source fallback明确仅预览，不称音画同步。每Draw沿用已验收freshV/F uniform reservation pair。
LCD当前scanout与必要GPU owner明确持有至processExit，不提前free或声称完整释放。

六TU严格SDK编译＋独立链接、elf-create／make-fself均rc0；C三路径PRIMARY LSP0，Python原属性／辅助发现保留。
独立GPU复核与主循环修复复核无P0/P1；初版logger gate BLOCK原样保留。最后一处日志写入耗时为P2记录，绝对deadline不累积漂移，不称实测fps。
冻结的aot_main/gxm_scene/native_gxm/native_mutex/debug_ui_gxp/gen_game字节未改。
SFO取实际Scene64，仅TITLE/STITLE改为MHGU Vita AVC Probe0002，其他字节不变。程序只含eboot＋SFO，资源ZIP逐字未变。

机器检查／SHA：`avc-loop-artifact-inspect-v1/summary.json`。**尚无PSV画面、byteorder、循环功能验收；不是完整游戏首版，也不算CG音画同步／菜单验收。**

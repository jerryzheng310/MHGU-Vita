# LoopProbe13：修正容量语义、生命周期与播放探针干扰

## 已核实并修复

- AAC：固定公开客户端 `avc-public-drain-v1/wiliwili-ffmpeg.patch:517-532` 在 Create 后按 SDK 返回的 `maxEsSize/maxPcmSize` 分配。现改为同样顺序，不再把返回需求误作容量超限；保留明确安全上界（ES 64 KiB、PCM 8192 B）、16-bit 与 LC/48k/双声道/完整 ADTS 校验。实际返回值及分配容量进入持久 snapshot，解码失败也不抹掉 Create 证据。未假定真机会返回 1792。
- 音频：独立 pthread、独立 MovieStore，连续真实 Decode → AudioOut；视频缓冲就绪后才启动。线程不写主日志，主线程读取有锁快照。停止并 join 后才能关闭存储、解码器及端口，失败保留 owner；全部 AU 都不产 PCM 不再报成功。
- 显存：Finish → 成功 Unmap → Free；Unmap 失败不释放对应 owner、不继续后续 case。修复 v12 先 Free 后 Unmap 的顺序错误。
- 播放探针：成功逐帧日志在格式化前限制为前 8 帧及每 64 帧，包含 scene/publish 内部路径；不再每 AU 刷盘，错误与阶段边界日志保留。增加 feed 总耗时、实际等待和 flush 统计。
- 排程：按排序后的源呈现时间表与输出 ordinal 使用绝对墙钟目标；日志操作后重算等待，呈现后统计迟到。返回 tag 仅诊断，不据它重排像素。音频首次 Output 提交墙钟仅作锚点，**不是已播样本位置，设备延迟未知**。
- 修复 v12 的日志缺参，给日志包装加 printf 格式检查。

## 不改与不声称

A/B/C 参数、guard、sentinel 扫描、PTS 重数判定、Stop drain 源码核对保留；`avc-v13-abc-source-check/summary.json` 中七个函数除 `expected_build` 的说明日志外逐字一致。未改资源或已验收场景源及 shader。

不声称：实机有声/流畅、精确音画同步、gapless、像素与输出 tag 对应关系、完整 ABC 实机验收、游戏 CG/菜单就绪。先前“InfoAac 不回显导致失败”和“PTS 倒退必然证明像素乱序”的推断均已撤回，原历史不改写。

## 验证与保留

- 最终 `sdk-v3`：8 TU + 链接 9 条命令全部 rc0、零编译警告；7 文件主动 LSP 无 primary 诊断，保留既有 malloc/free 所有权与 O_WRONLY 辅助提示。
- 生产 v148：418 单元归档及生产/诊断双链接 rc0；诊断 ELF SHA 仍为 `25cfc5422c02553817cd94ead0b0cdd0c74c235ddc628aa1e7617fd1cf774677`，已验收场景二进制未变。
- VELF、SELF、VPK CRC、SFO 非标题字段和资源 ZIP SHA 检查通过；TITLE_ID 仍 `MHGU00071`。
- 保留 sdk-v1 的 Werror 失败、两轮 BLOCK 审查、所有 partial/静态错误与 fresh 快照授权链；sdk-v2 是最后日志修正之前的旧状态，交付使用 sdk-v3。审查代理两次不当全量 grep 均只停止对应搜索进程，未称为合规核验。
- 精确源/产物 SHA：`avc-loop13-artifact-inspect-v1/summary.json`。代码审查通过不替代实机验收。

## 交付

程序：`build/vita-vpk/avc-loop-probe-v13/MHGU-AVC-LoopProbe13.vpk`。旧资源 ZIP 不变，无需重传。

日志：`ux0:/data/mhxx/avc-abi-probe-v13.log`，同名旧文件先保留改名。

先播放约 51 秒单片，再做不显示画面的 A/B/C 测量；START 可取消播放后继续测量。请反馈声音、画面连续性与音画对应，并带回整份日志，不必手选行。

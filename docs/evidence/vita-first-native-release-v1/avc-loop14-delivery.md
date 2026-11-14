# LoopProbe14：修正 AudioOut 正返回处理与呈现相位

v13 实机原日志完整保存在 `avc-loop-psv-capture-v13/`：AAC 已打开成功，真实 Create 返回 `wordLength=16 maxEsSize=1792 maxPcmSize=4096`，首 AU 后失败在 OUTPUT（stage 13），原始返回为正数 `0x400`，却被本地 `rc != 0` 中止。不能把这个正值解释成已播样本数，也不能把它当负 SDK 错误。

## 修改

- 所有 `sceAudioOutOutput`（含 drain）仅负值判 API 错误。提交计数只用配置的 1024 帧块，不使用返回值换算字节或播放位置。快照保留原值、正返回次数、真实 Output 耗时及实际 PCM 的非零样本/峰值；不加音量增益、不合成静音。
- 视频先完成 Draw/EndScene/Finish，再等提交时隙。首次验证锁存记录实际 VBlank 计数，后续用源呈现时间差与查询到的理论刷新率计算目标计数，按真实 GetVcount 提交 NEXTFRAME。记录实际计数增量、间隔、错过时隙；异常明确回退墙钟，不猜 60 Hz、不按未经证明的 tag 重排像素。
- START 在提交前取消不发布帧，帧数不增加；Finish、Unmap-before-Free、音频 join-before-close 保持。首帧相位偏差如实记录，不宣称已知音频延迟或精确同步。

## 验证

独立只读审查 PASS；严格 SDK 8 TU + 链接全部 rc0，零编译警告；主动 LSP 无 primary 诊断，保留 O_WRONLY 辅助提示。A/B/C 核心函数、参数、guard、Stop 预算源码与 v13 逐字一致。冻结场景源/shader、native_aac 与资源不变；本次没有声称新的生产构建。

VELF/SELF/VPK CRC、eboot、SFO 非标题字节及资源 SHA 检查通过，TITLE_ID 仍 MHGU00071。具体 SHA 见 `avc-loop14-artifact-inspect-v1/summary.json`。

过程偏差保留：video.c 做了未经事前 fresh GO 的第二次编辑，未伪造中间快照、未回滚重做；实际最终状态经独立审查、父侧关键路径核对和严格编译。实现代理还执行过两个空操作 shell，审查代理执行过一次只读 ls，均记录而不归类为合规。

## 交付

- 程序：`build/vita-vpk/avc-loop-probe-v14/MHGU-AVC-LoopProbe14.vpk`
- 日志：`ux0:/data/mhxx/avc-abi-probe-v14.log`
- 原资源 ZIP 不变，无需重传。同名旧日志先保留改名。

先播放一片，之后进行无画面的 A/B/C 测量。请反馈声音、连续性与音画对应，并带回整份日志。**尚未实机验证有声、流畅或同步，也不是游戏流程验收。**

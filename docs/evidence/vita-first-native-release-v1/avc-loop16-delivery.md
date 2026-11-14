# LoopProbe16：真实帧缓冲按显示序出队

## 依据与边界

v15 用户报告开头即卡顿，87 个成功呈现输出的 16 点样本均不同、采样约 6–7µs；同期没有记录到错过时隙。对设备使用的同一份 H.264 做前 120 帧离线资产取样，不改动/重编码资源：87/87 实机样本的独立 RGB L2 最近候选与返回 tag 的显示帧编号一致，候选序列有 40 次倒退，如 `…5,8,6,7,12,10,9,11…`。L1 为 84/87 一致，整组逐字节完全匹配仅 1/87。

这是支持当前开头内容跳序的强证据，**不是整帧等价、LCD 内容或通用 SDK tag↔像素保证**。原始分析的严格 exact-match claim gate 仍为 false，不改写成通过。数据见 `avc-v15-content-interpretation-v1/`；首次分析的 KeyError 失败、脚本 fresh 修正与新目录 v2 成功均保留。

## 本版修改

preview 使用四个独立 2MiB 物理输出槽，单次 Decode/Stop **仍为 cap=1**，只把唯一输出指针转到空闲槽。输出真实图像保留在该槽，按唯一 tag 映射到源显示帧编号；只有 next rank 到齐才呈现、Finish 后还槽，期间不覆盖、不跳帧、不合成、不复制整帧。完整输入索引的队列仿真最大 pending=3，使用四槽并保留真实溢出检查，未知/重复/冲突 rank 直接失败，不猜帧。

Stop 尾帧进入同一队列，原 8 次预算不变；完整结束必须计数完整且队列为空。CONTENT 同时记录实际显示编号、解码到达编号、原 AU/tag/槽号。取消只计未显示 pending，不伪报完成。

所有四槽先 Finish/Unmap 成功再 Free；失败静态保存实际 ctrl、UID/base/bytes/owned，而不只保存布尔标志，显式阻止后续 case。音频、GXM/shader/VBlank 节拍和资源均未改。ABC 核心函数、参数、guard 和 Stop drain 源码与 v15 逐字一致。

## 验证

独立审查队列主体五项 PASS，唯一 BLOCK 是失败 owner 元数据丢失；原报告保留，fresh 快照后作一次限定修正，父侧核对真实静态所有权和入口阻断。最终 sdk-v2 的 8 TU + 链接全部 rc0，零编译警告；主动 LSP 无 primary 诊断，保留 O_WRONLY 辅助提示。sdk-v1 为修正前状态，未冒充最终产物。

保留首次 37/38 partial 编辑盘面与后续 fresh GO，不回滚、不自动重试。VELF/SELF、VPK CRC/eboot、SFO 非标题字节、冻结源与资源 SHA 检查通过。具体 SHA：`avc-loop16-artifact-inspect-v1/summary.json`。

尚未在 PSV 验证四槽轮换、整片关联及流畅/同步，不是原 CG→菜单或可玩首版验收。

## 交付

- 程序：`build/vita-vpk/avc-loop-probe-v16/MHGU-AVC-LoopProbe16.vpk`
- 日志：`ux0:/data/mhxx/avc-abi-probe-v16.log`
- 资源 ZIP 不变，无需重传。

请先看同一个开头是否还会前后跳动、声音是否保持。可以播完整片；若提前结束，请按 START 后带回整份日志，以保留队列和内容统计。

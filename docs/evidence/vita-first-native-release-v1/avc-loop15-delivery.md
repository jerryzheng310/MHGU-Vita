# LoopProbe15：只观察解码内容，不改播放策略

v14 用户已确认声音有了，但画面多数仍卡顿。原日志完整保存于 `avc-loop-psv-capture-v14/`：音频持续输出且 PCM 非零；显示记录点多数为每 2 个 VBlank / 约 33.37 ms，1088 帧的累计时隙错过计数为 1。这不是逐帧像素内容的证明，也不能否定用户观察。

## 唯一增量

preview 每个有效解码输出在 guard/meta 检查后，只用 16 次 4 字节读取取 8×2 内点（x=106,213,320,426,533,640,746,853；y=180,360）。记录原始 16 word、明确字节序的 FNV64、与上一组 16 点的精确 memcmp 结果、连续相同次数和采样耗时。仅成功锁存后记录两行 CONTENT；退出 preview 后只记录一次 summary，区分已采样/已显示。

不做全帧扫描、CSC、缩放、CPU 渲染、缓存维护、重编码或像素重排。音频线程、presenter 与 VBlank 排程逐字未改；ABC 核心函数、参数、guard、Stop 预算源码与 v14 逐字一致。资源不变。

**限制**：16 点相等不等于整帧相等；不能证明 H.264 POC/显示顺序、tag 与像素对应、GXM 缓存或 LCD 内容。这是定位增量，不宣称已修复卡顿。sample_us 仅采样+哈希耗时，新增日志成本仍在 feed_wall 内，预计整片新增日志不足 1MB，保留原批量落盘机制。

## 验证与过程

8 TU + 链接全部 rc0，零编译警告；主动 LSP 无 primary 诊断，保留 O_WRONLY 辅助提示。编辑器对新增 `_Static_assert` 的 reserved-name 报告未促使删除有效 C11 断言；严格编译接受它们。独立静态审查 PASS，日志拼接最大长度低于 768B。

审查期间原子代理输出文件被改写，审查者回报写到了该实现输出路径，不符合只读合同。原实现报告此前已保存为 `avc-loop15-sdk-inspect-v1/implementation.md`，未覆盖；变更后的外部输出另存 `avc-v15-report-provenance/`。源码仍与编译 SHA 一致，不把该偏差改判为合规。

VELF/SELF、VPK CRC/eboot、SFO 非标题字节、冻结源与资源 SHA 检查通过。具体 SHA：`avc-loop15-artifact-inspect-v1/summary.json`。尚未实机验证本版，也不是游戏流程验收。

## 交付

- 程序：`build/vita-vpk/avc-loop-probe-v15/MHGU-AVC-LoopProbe15.vpk`
- 日志：`ux0:/data/mhxx/avc-abi-probe-v15.log`
- 旧资源 ZIP 不变，无需重传。

请播放到明显卡顿的运动片段，按 START 正常结束播放后带回整份日志，便于保存 CONTENT summary；不必手选字段。若直接退出，也会保留已经批量落盘的逐帧记录，但可能没有尾部统计。

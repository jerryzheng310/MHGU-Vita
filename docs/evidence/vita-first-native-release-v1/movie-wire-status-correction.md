# Movie wire 状态值修正与 Decoder 参数纠错

`1018805`／v140 的编译、链接与旧复核结果保持原样；它们没有发现下面的数值错误，不代表该版 wire 状态正确。
`movie-status-literal-finding-v1` 逐字记录了实际源码与 SHA：

| 宏 | 错误源码（十进制） | 原库要求／现修正 |
| --- | --- | --- |
| STATE | 1000u | 0x1000u |
| SEEK_EOS | 1002u | 0x1002u |
| FORMAT | 1006u | 0x1006u |
| NO_SAMPLE | 2000u | 0x2000u |
| READ_ERROR | 5007u | 0x5007u |

五项均已改为显式十六进制，另加 C11 `_Static_assert` 的 wire-value 编译期约束；OK 仍为 0。
未把普通编译通过当作协议值验证。辅助命名规则对 `_Static_assert` 报的六条保留名发现保留、不 suppress；
Vita SDK 的实际 `-std=c11` 编译通过，当前 LSP 单路径检查通过，不将早先 batch timeout 写成 clean。
v142 的 418 对象／双链接、逐值机械核对与最终源码 SHA 见 `native-aac-final-review-v1/summary.json`。
没有上机执行、CG／菜单／声音验收，也没有重写旧 commit／失败工件。

另：报告 `3792d9ec-…` 中“Decoder 19 槽没有 stack 参数、r4:r5/r6 传入参数”的结论不采信。
公开尾调 wrapper 不读取 SP，不等于没有栈参数；原实现已在 `movie-decoder-impl-v1` 取证：

- `DecoderImpl::SendInputBufferForDecode@0x3429d4`：push16、fp=entrySP−8，
  `0x3429f4/f8/fc` 读 `[fp+8/+12/+16]`，对应 entrySP+0/+4 的 int64 timestamp 与 +8 的 flags。
- `AcquireOutputBufferIndex@0x342b04`：push36、fp=entrySP−8，`0x342b34` 从 `[fp+8]` 读最后一个 int*。

故 Send 为 this/index/offset/size=r0–r3、timestamp=STK0/1、flags=STK2；AcquireOutput 最后一指针为 STK0。
基准在这些位置使用 STK 的方式不能按该错误报告“修”成读取 r4–r6。旧报告保留，不修改原文。

# AVC ABI 日志探针：授权与边界

用户最新授权原文：**“日志探针验证视频缓存/排空ABI，可酌情联网搜索”**。
这是针对本轮视频 ABI 的探针／公开检索例外，不是把后续正常验收节点改成逐函数试包，也不是 CG／菜单验收。
不下载私有 SDK、不改全局 SDK／模型／服务配置；不复制第三方实现、shader 或 GXP 到产品。

## 已取得的证据

- 本机公开头只有六个 typed Init／Term／Query／Create／Delete／Decode API。
- `avc-public-client-v1` 保存固定版本 Moonlight 的 API 用法：RGBA、pitch=像素宽、单 picture、主内存 PHYCONT_NC、DPB 向上取整 1MiB、ES 尾部64B padding。它不是本机硬件证明。
- `avc-public-drain-v1` 保存固定版本公开客户端及 Vita3K 的声明，两者一致：
  `DecodeStop(Ctrl*, ArrayPicture*)`、`DecodeAvailableSize(Ctrl*)`。只声明这些公开导出，不用 Internal／UnmapMem 等接口。
  Vita3K Stop 仅回声最后 metadata、不写图像，**不可拿模拟器当 drain 已证明**。
- 真实客户端按 90k 时间戳提交并从 picture 取回；本轮仍需实机核对，不由字段名猜单位／回显／排空张数。
- `movie-avc-sps-v1` 扫全部 AU：coded960×544、visible960×540、ref4／reorder2。不能丢最后两帧或重编码 b0 绕过排空问题。

## 最小实现与资源

只新增独立探针入口与 direct-SDK 构建脚本；不改 aot_main／gen_game／accepted GXM 场景，不接默认 production。
复用真实 movie_catalog／movie_store；程序 VPK 与资源 ZIP 分开。
`avc-probe-assets-v1` 逐字复制完整 movie05 native store（1535视频 AU），使用一条实际 MVMC record。
独立资源根 `ux0:/data/mhxx/data/native/probe-avc-v1`，不覆盖 native/media 的已有目录表、用户原件或 debug/aot.log。
日志必须独占创建版本化新文件；不使用 O_TRUNC、不覆盖旧失败。

## 计划测量

固定、独立的三组 case，逐组成功清理后才能开下一组：

1. RGBA、numOfElm=1，完整正常 AU 提交后 Stop。
2. RGBA、numOfElm=2，两块各自完整合法缓冲；同样喂流并 Stop。
3. RGBA、numOfElm=1，每 AU 后增加一次 typed Decode(es.size=0) 取输出，再 Stop。

初始化960×544／ref4／stream1。DPB按实际 Query分配，输出 buffer 前后保护区、UID0独立 owner 标记；
失败 Delete／Term／Free 留下真实 owner 并停止，不借失败继续测新配置。
正常 AU 不截断、不改 SPS。已知源 PTS 使用明确的 `floor(index.pts_us×9/100)` tag；DTS 未知标志全FFFFFFFF。
记录入流／空 AU／Stop 各自 rc、numOfOutput、输入余量、图片尺寸／pitch／crop、PTS与像素修改、canary。
计数与 PTS 多重集按全部1535源帧**精确**核对，不使用一帧／时间容差。
重复 Stop 有明确安全上限，超出／重复PTS／帧数不符都不判通过，不偷偷丢弃输出。
原生负 rc、越界、canary破坏立即停；纯测量不符保留 FAIL，可在清理成功后执行下一组预定独立对照，不能改 expected。

此探针暂不 GXM 呈现、不播音；CPU对硬件输出做 canary／摘要不是 CPU 解码或软件渲染。
不据此宣称 GPU cache一致性、原版 CG音画同步、原片EOS调度或可玩首版。
TITLE_ID仍是MHGU00071；打包从实际旧SFO派生，仅改TITLE／STITLE并逐字段验证。

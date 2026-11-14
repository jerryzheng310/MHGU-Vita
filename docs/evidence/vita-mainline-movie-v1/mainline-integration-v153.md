# v153 主线集成候选（未就绪）

- VPK：`build/vita-vpk/mainline-integration-v153/MHGU-Mainline-WIP.vpk`
- 大小：75,954,165 B；SHA-256：`71322c6a9bc7a934322be68d340fa2fd899fc4e9c4db75936070e6e5465a46b5`
- TITLE：`MHGU Vita Mainline WIP1`；TITLE_ID：`MHGU00071`。同 ID 安装会覆盖现有 CG／Scene64 应用，不推荐作为可玩版安装。

这是原静态 AOT 生产入口的集成构建产物，不是独立 CG／Scene64 包，不是原开场 CG→菜单功能交付。原游戏流程仍 **0/5**，未实机；不以此包逐 bug 请求设备测试。

## 本轮真实内容

原 AVC／AAC Decoder 接显式零字节 EOS（输入／输出 flags4），视频仅 EOF 后真实 Stop／排空全部真实帧，再发布不占硬件帧槽的协议标记；AAC 先交还已有 PCM，不生成静音或虚构 drain API。四个 guest EventType 指针通过原 nn::os SignalEvent／ClearEvent 处理，完整保存 Cpu、锁外 guest_call；producer 锁内准备通知／pin，逐事件 revision 修复旧 Clear 覆盖新 Signal。

420 对象全部编译成功、零编译警告；生产／诊断链接 rc0、strong undefined 0，gamelib `7a0d2ff5f685605a`／原指令策略不变。生产 ELF 160,037,892 B，SHA-256 `ce2da6b12abbfb1486d3ba244061a5a2ba9a425e0649be6397132b6f169120cf`；诊断与 v151 逐字节相同。SELF 已由实际 VitaSDK 工具生成，包内 eboot 与磁盘逐字节相同；SFO 只改 TITLE／STITLE，其余字节不变。VPK 仅含程序与 SFO，不包含原始资源。

## 硬缺口

- 原 game Draw／Present → 原生 GXM 消费链及生产显示初始化未接；不能强行将窗口 backbuffer 替换为最近电影帧。
- `native/cpu` 真实资源内容／ARC member 与 native TEX／原菜单字体 UI factory 未闭合；不能创建空根目录冒充就绪。
- 原游戏音频服务、BGM／SFX 与部分 VI／raw HID 等服务仍缺。
- NV12／EOS／事件 HLE 未在 PSV 验收；flags2、seek、video Flush 仍不支持。

## 证据与保留的失败

- [最终构建检查](eos-events-build-inspect-v153-v2/summary.json)
- [包／SFO／程序检查](mainline-vpk-inspect-v153/summary.json)
- [原 caller EOS／事件静态切片](eos-events-original-v1/index.json)、[事件 thunk 解析](eos-event-thunks-v1/index.json)
- v152 归档成功但事件并发审阅 BLOCK，未用于出包；v153 修正后限定静态复核通过。各 fresh 实际副本／GO 留在 `build/vita-mainline-movie-v1/`。
- 最终检查 v1 误把生产专有 HLE／service anchors 条件套到诊断 ELF，脚本失败原样保留；v2 仅纠正模式区分，生产条件不放宽。

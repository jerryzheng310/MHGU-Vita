# LoopProbe04：首帧显像，保留完整检查

v3日志证明实际HW AVC已Init/Query/Create/Decode成功，有352条真实像素写入记录；用户说明等约一分钟后手动退出。
当时仍在A组、没有进入GPU，不是崩溃/解码失败/完整排空结果。旧日志与其缺终态事实保留。

- 新VPK：`build/vita-vpk/avc-loop-probe-v4/MHGU-AVC-LoopProbe04.vpk`。
- **原资源ZIP继续使用，无需重传**，根仍 `ux0:/data/mhxx/data/native/probe-avc-v1/`。
- 日志：**`ux0:/data/mhxx/avc-abi-probe-v4.log`**；保留v1/v2/v3，同名v4旧文件须先复制／改名，禁止覆盖。

本版不再先黑屏跑完整三组。A的decoder/out0分配成功后启动presenter，首个有效真实输出即尝试显示；
A/B/C测试期间显示实际帧，测试显示不锁source节拍、不称播放fps。三组完成后仍进原片循环，START退出循环，目前无声音。
输入包、cap1/2、zeroAU、PTS多重集、全guard、全payload sentinel、Stop尾帧与计数判定不减；GPU加入矩阵共存环境已在日志明确标注。
若GPU失败，记录display_error/disabled/owner保留，不画假帧，不重试失败presenter；独立硬解测量仍可进行。

优化是字节／IO路径而非降测：完整RGBA先复制到64B对齐普通进程BSS，再按原算法遍历全部522240 word；
changed/first仍全字检查，digest仍与旧版一样每128 word取样，不虚称全帧CRC。GPU采样仍来自同一副本的原字节上传，不CPU渲染/CSC/缩放。
每AU的原日志行合并到64KiB RAM buffer，任何return均flush，Native错误行先交flush再cleanup；
manual退出可能丢当前AU尚在RAM的尾行，不能把缺终态写成成功。初始化、Stop、cleanup、summary仍直接写盘。
性能改善是实现目标，**尚无v4实机耗时／画面结论**；HEARTBEAT elapsed_us用于下一次实测。

6TU严格SDK编译／链接、velf／SELF／VPK检查通过。C最终LSP一条clean、一条timeout，不写全clean；Python旧属性／辅助发现保留。
SFO只TITLE/STITLE改Probe0004，TITLE_ID仍MHGU00071覆盖当前同ID程序、不动数据。

两个静态review已复核运行路径。原display review的BLOCK仅为无条件visible措辞，fresh实际快照后改为display_enabled/visible_claim=none，父独立核diff。
过程违规不改判：worker未经freshGO二次edit删除2行新增断言；中间实际SHA/mtime未知，不重构盘面、不称等同合规一次写；
第二个措辞worker擅用只读ls亦保留。现盘面经快照／审查／SDK验收，仅代码与包验收，不是PSV/CG音画/菜单/可玩首版验收。

机器SHA／路径：`avc-loop04-artifact-inspect-v1/summary.json`；后续请回传v4日志并说明画面、颜色、方向是否正常。

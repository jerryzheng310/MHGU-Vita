# v62 PSV独立最小3D控制正向结果

用户明确“实机能看到三角形和方块，依旧是全黑”，其中黑指原场景。原始v62日志、SHA／mtime、来源和抽取原文见`provenance.json`。

- 新3D程序Check／Register／Create均0，ready1，defaultUB raw0/0，POSITION resource0。
- 两次tri stream／Draw0；总提交56/56、318676 indices。原55Draw仍在同一个完整scene中。
- 原576采样变为512清屏＋64其他，corner为`FFFFFF00`（青色），center仍`1E1E1E1E`。
  这与左上8×8窗被新青三角覆盖吻合，且用户肉眼确认同一标记。
- 右上green Fill／Finish0，回读1024green/sentinel0；显示控制仍正向。
- CPU原sky uniform仍准确identity＋tint1；只证明CPU写入，不证明该原程序GPU消费。

结论：独立无uniform／纹理的3D vertex→fragment→colour store→回读／可见显示已有正向证据。
不再将问题归因整个GXM不能绘制、全scene完全不store或LCD／文件系统不通。
原MVP顶点程序／其default uniform交付、原片元程序／varying／texture／tint等仍需区分。
同scene末尾控制成功降低整体负载／PB完全丢弃的嫌疑，不扩大成任意工作负载的容量证明。

这不是原55Draw、纹理、骨架、CG或原版菜单通过。当前仅记录证据，未改源或另发包。
后续交叉校准仍为只读方案，不自动新增程序／内存或改写原shader。

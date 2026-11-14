# 当前计划

唯一有效队列。事实盘面见[实际状态](status.md)，目标见[要求](requirements.md)，
离线转换见[离线资源](offline-assets.md)，电影边界见[原生媒体](native-media.md)。独立 CG 已验收，见[技术基线](native-movie-playback.md)；当前接缝见[主线续接](mainline-resume.md)。

## 队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **把已验收 CG 后端接回主线 movie::Decoder** | 先核实原视频 OutputBuffer／MediaData／lease／色彩格式，再复用 native AVC、cap1 四槽真实帧队列、GXM 和 AAC/AudioOut；保持原 guest ABI／句柄语义，不将 native 指针塞进 guest；不再开启独立 CG 探针循环 |
| 2 | **真实 ARC／TEX 与菜单所需直接文件／转换资源** | 文件层已有原 SDK MountHost＋只读 HostFs；继续接原 ARC-entry／factory／native TEX GPU 消费与必要 BGM／GUI 等转换。未知格式明确 unsupported，`gameComplete` 仍 false；不恢复 RomFS，不把 native BC 冒充 TEX／ARC，不因文件层通过就称完整 loader |
| 3 | **原版 boot／开场 CG → 可操作原版菜单**（下一正常实机节点） | 在真实游戏调用中验证 CG 音画、继续／跳过、EOS 及干净切换；随后原版菜单可操作，含 BGM 与按键音效。独立 movie05 已验收不代替此整合节点 |
| 4 | 选档 → 建角 → 进村 | 逐项以真实画面、声音与操作验收 |

## 验收口径

- v64 诊断场景是原资源图形基线；独立 v16 movie05 CG 音画也已由用户确认。二者均不代替原游戏 boot→开场 CG→菜单整合验收。
- 下一正常实机节点是**完整原版 CG → 可操作原版菜单（含音效）**；不发只阶段日志包，不按单个 bug／函数停点发 probe 包。
- 功能由用户在实体 PSV 确认；父会话只做代码审查与交叉编译／产物检查。

## 边界

- 复用优先：`references/MHGURecomp` 只读，基准已有原函数不重复手写。
- 生产与诊断链接分开：轻量诊断 link 不塞游戏表／生成代码；完整 AOT 链接模式保留。
- 程序 VPK 与纯资源 ZIP 分开；资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`。每次启动先删除旧运行日志再新建，一次启动只初始化一次；不再要求为启动手工改名旧日志。
- 原版 romfs 只作开发机离线脚本输入；端上只直接读转换后的文件。未知格式明确 unsupported，不假成功。
- 不替换官方菜单、不软件渲染、不重写基准原函数；旧解码／3DS WIP 保留但不作活动推荐。

## 已退出本页

Scene38／UBC3 直通探针、InitLinear、PVRTC4 fallback 仍是历史候选，见[纹理路线](textures.md)与
[历史归档](archive/README.md)。**恢复现有 RomFS storage／虚拟 RomFS 镜像（表在 RAM＋松散 payload）
已由用户否决，不再出现在队列**；archive132 中断且无结果，见[已撤回候选](evidence/vita-production-romfs-v1/README.md)。

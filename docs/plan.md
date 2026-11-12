# 当前计划

唯一有效队列。事实盘面见[实际状态](status.md)，目标见[要求](requirements.md)，
离线转换见[离线资源](offline-assets.md)，电影边界见[原生媒体](native-media.md)，本轮证据见[首版准备记录](evidence/vita-first-native-release-v1/README.md)。

## 队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **补齐离线各类型 converter**（纹理首阶段已做） | 每类资源有真实离线转换或明确 `unsupported`，不假转换；`scopeComplete` 只对当前选择成立；`gameComplete` 只有完整 game loader 验收后才可能为 true。10 段 CG 的原生流／索引已准备，端上播放未接；BGM／GUI／LMT 与完整游戏目录 ZIP 未完成 |
| 2 | **定位真实 ARC／TEX 资源入口＋直接文件 HLE** | 文件层已通过 SDK 原 MountHost＋只读 HostFs 编译／双链接；继续接原 ARC-entry／factory／native TEX GPU 消费，不把文件层通过当完整资源 loader；PSV 不读／挂载／构造 RomFS，不恢复 fsp storage；不给 guest 返回 native BC 冒充 TEX／ARC；不加日志 forward 探针 |
| 3 | **接原版 boot／CG／声音／菜单**（下一正常节点） | 生产 boot 监管已 SDK 编译／链接，接真实 Extractor／Decoder／音频／GXM／原片 EOS 时钟后，用户实机确认完整原版 CG 出声出画、可继续／跳过、不残留旧帧旧音；随后可操作原版菜单，含 BGM 与按键音效 |
| 4 | 选档 → 建角 → 进村 | 逐项以真实画面、声音与操作验收 |

## 验收口径

- v64 诊断场景只作回归基线：它已在实体 PSV 显示原资源场景，但不是游戏启动，也不是 5 场景验收。
- 下一正常实机节点是**完整原版 CG → 可操作原版菜单（含音效）**；不发只阶段日志包，不按单个 bug／函数停点发 probe 包。
- 功能由用户在实体 PSV 确认；父会话只做代码审查与交叉编译／产物检查。

## 边界

- 复用优先：`references/MHGURecomp` 只读，基准已有原函数不重复手写。
- 生产与诊断链接分开：轻量诊断 link 不塞游戏表／生成代码；完整 AOT 链接模式保留。
- 程序 VPK 与纯资源 ZIP 分开；资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`。
- 原版 romfs 只作开发机离线脚本输入；端上只直接读转换后的文件。未知格式明确 unsupported，不假成功。
- 不替换官方菜单、不软件渲染、不重写基准原函数；旧解码／3DS WIP 保留但不作活动推荐。

## 已退出本页

Scene38／UBC3 直通探针、InitLinear、PVRTC4 fallback 仍是历史候选，见[纹理路线](textures.md)与
[历史归档](archive/README.md)。**恢复现有 RomFS storage／虚拟 RomFS 镜像（表在 RAM＋松散 payload）
已由用户否决，不再出现在队列**；archive132 中断且无结果，见[已撤回候选](evidence/vita-production-romfs-v1/README.md)。

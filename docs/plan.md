# 当前计划

唯一有效队列。事实盘面见[实际状态](status.md)，目标见[要求](requirements.md)，
纹理边界见[纹理路线](textures.md)。

## 队列

| 序 | 工作 | 完成口径 |
| --- | --- | --- |
| 1 | **准备核对／恢复现有 RomFS storage 与生产 boot 监管**（未实施） | `fs.c` 的 `romfs_base` 路由与 fsp 200／203 处理核对／恢复；生产入口调用 `rt_boot_start` 后 query `main_finished`、释放 BUSY、确认 `RELEASED` 且无 owner／NPDM 再退出；日志带真实 stage／rc |
| 2 | **原版 CG 音画** | 用户实机确认：原版 CG 出声出画、可继续／跳过、不残留旧帧旧音 |
| 3 | **可操作原版菜单（下一正常节点，含音效）** | 用户实机确认：Switch 原版单屏 UI，按键导航／确认／返回，BGM 与按键音效正常 |
| 4 | 选档 → 建角 → 进村 | 逐项以真实画面、声音与操作验收 |

## 验收口径

- v64 诊断场景只作回归基线：它已在实体 PSV 显示原资源场景，但不是游戏启动，也不是 5 场景验收。
- 下一正常实机节点是原版 CG → 可操作原版菜单（含音效）；不按单个 bug／函数停点发 probe 包。
- 功能由用户在实体 PSV 确认；父会话只做代码审查与交叉编译／产物检查。

## 边界

- 复用优先：`references/MHGURecomp` 只读，基准已有原函数不重复手写。
- 生产与诊断链接分开：轻量诊断 link 不塞游戏表／生成代码；完整 AOT 链接模式保留。
- 程序 VPK 与纯资源 ZIP 分开；资源根 `ux0:/data/mhxx/data`、日志 `ux0:data/mhxx`。
- 不替换官方菜单、不软件渲染、不重写基准原函数；旧解码／3DS WIP 保留但不作活动推荐。

## 已退出本页

Scene38／UBC3 直通探针、InitLinear、PVRTC4 fallback 不再出现在队列；它们是历史候选，见
[纹理路线](textures.md) 与[历史归档](archive/README.md)。

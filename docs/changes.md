# 变动记录

## 当前方向调整

- 以 `references/MHGURecomp` 为移植 Vita 的代码基准，直接复用其 AOT 生成器、runtime 与适用代码，不继续逐函数重复手写。
- 开发侧负责代码审查、必要编译和产物检查；功能由用户上机确认，不再扩建功能测试、夹具或证明工程。
- 重整 16 份活动文档，新增[基准复用地图](mhgu-recomp-reuse.md)，移除两份过时页面：`mhxx-3ds-vita-feasibility.md`、`reference-audit.md`。删除重复切片进度、旧任务队列与过程流水账，保留有用的[3DS 输入资料](mhxx-3ds-pack-analysis.md)。
- 现有源码保留待审，未验收仲裁后端暂停；生产入口尚未替换，不把方向调整称作移植完成。目标、音频要求、资源路径与程序／资源分包约定不变。

## 历史

旧变动正文在 Git 历史中；原始输出、失败与设备记录保留于 `evidence/runtime/`、`evidence/static-native/` 及原构建目录，不再复制到当前计划。

本轮实际文档原件保存在 `evidence/static-native/engine-entry-chain-v1/docs-rebase-mhgurecomp-preimage-v1/`、`docs-rebase-mhgurecomp-pack-preimage-v1/`；审查后修订前原件在 `docs-rebase-mhgurecomp-review-v1/`。源码、游戏输入、参考工程、资源与历史产物未作清理。

当前任务见[计划](psv-port-plan.md)，真实盘面见[状态](implementation-status.md)。

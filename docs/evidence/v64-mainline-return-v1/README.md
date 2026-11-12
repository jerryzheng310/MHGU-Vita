# v64 主线回归：文档整理运行

本轮只改文档，不写代码、不跑生成／构建／测试、不改 Git。目标是把 v64 实机验收与正确的纹理／骨线
路线收口为精简活动页，同时保留旧正文与失败记录。

## 快照

- `docs-before-v1/`：整理前 14 个文档的实际字节／SHA-256／mtime 快照，manifest 在
  `build/vita-mainline-return-v1/docs-before/manifest.json`。
- `archive-active-history-v1/`：`docs/archive/{graphics,textures,status}-before-v64-acceptance.md`
  的原样正文归档；每份带 303–307 B 历史前缀，body 与整理前实际文件逐字相同。
- `build/vita-mainline-return-v1/evidence-readme-before/`：`vita-uniform-lifetime-v1/README.md`
  整理前快照，供本轮顶部更新／末尾状态说明对照。

## 当前入口

- v64 实机验收：[vita-native-scene-accepted-v64-v1](../vita-native-scene-accepted-v64-v1/README.md)。
- 历史归档说明：[docs/archive/README.md](../../archive/README.md)。
- 活动主线：原版 CG → 可操作原版菜单；RomFS storage 与生产 boot 监管仍是准备项，未实施。

## 边界

原始失败 evidence／refs／debug／oldpack／WIP 全部保留；活动页只移除旧待办、猜测与反复校准叙述，
不改判历史。生产与诊断链接分开，轻量诊断 link 不塞游戏表。

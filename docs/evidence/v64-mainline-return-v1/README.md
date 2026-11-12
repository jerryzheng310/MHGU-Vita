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
- 活动主线：离线各类型 converter → 定位真实 ARC／TEX 资源入口与直接文件 HLE → 接原版
  boot／CG／声音／菜单；下一正常实机仍是完整原版 CG → 可操作原版菜单（含音效）。
- 原版 romfs 只作开发机离线输入，端上只直接读转换文件；虚拟 RomFS 候选已撤回，archive132
  仅 started、无结果，见[已撤回候选](../vita-production-romfs-v1/README.md)。

## 边界

原始失败 evidence／refs／debug／oldpack／WIP 全部保留；活动页只移除旧待办、猜测与反复校准叙述，
不改判历史。生产与诊断链接分开，轻量诊断 link 不塞游戏表。

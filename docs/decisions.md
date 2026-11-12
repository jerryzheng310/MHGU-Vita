# 当前决定

已经拍板、不再重复讨论的条目。历史过程与逐轮失败不在本页，入口见文末。

1. **基准**：只读 `references/MHGURecomp`（`c25f1c88f3acb1eb0d44b15aabf95c0833b20168`），
   复用其 AOT 生成器、runtime 与代码；不重复手写基准已有的原函数。输入是
   `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}` 与 `updated/romfs/nativeNX/`。
2. **系统接口**：Horizon SVC／nnSDK 按 Switch 语义接 VitaSDK 真实能力，句柄映射到真实 Vita 对象。
3. **图形**：不做 NVN 翻译；NVN 入口只作场景提取，渲染用 GXM 自建，shader 本项目自写并离线编 GXP。
4. **纹理**：世界纹理用 BC1／BC3 原始块直通（UBC1／UBC3）；TEX Tegra blocklinear → tight linear BC
   中间态 → GXM 块 Morton swizzled，BC 块不解压、不改字节；资产只走 `TextureInitSwizzled`。
   当前场景 ABGR＋REPEAT；白 RGBA8 只作既有 utility。A8B8G8R8 只用于 UI／字卡／调试；ETC1、PVRTC4、
   InitLinear 是历史候选，不再作为当前路线。详见[纹理路线](textures.md)。
5. **预算**：运存 256 MiB、显存 112 MiB（真机 `BUDGET_INFO`）；纹理 80 MiB；**MSAA 关闭**
   （单点定义在 `src/platform/vita/render_config.h`）。详见[内存](memory.md)。
6. **内存策略**：主线硬要求是"不被拒绝"。做法是额度上限＋短授予＋守卫间隙，让越界变成带地址的
   fault；不做稀疏提交（Vita 无按需分页，用户态不可实现）。
7. **不用通知气泡通道**：`sceNotificationUtilSendNotification` 在本机真机会在模块偏移 `0xd4` 崩溃
   （两次转储同源）。
8. **验收**：代码正确性由父会话审查＋交叉编译／链接／产物检查；功能由用户在实体 PSV 确认。
   不按单个 bug 或函数停点发包装机。
9. **交付**：程序 VPK 与纯资源 ZIP 分开；用户原始资源不进 VPK；资源根 `ux0:/data/mhxx/data`，
   日志 `ux0:data/mhxx`。
10. **历史**：只保留在 Git 与 `docs/evidence/`；当前文档不重复逐轮流水、旧产物身份与路线反复。
11. **v64 逐 Draw uniform**：每个真实原 Draw 在 program 绑定后各自 ReserveV→写原 MVP16→ReserveF→写原
    tint4→Draw；bone LESS／ALWAYS、gizmo backdrop／每轴各一对；删除提前未消费的预留。default
    container 14 不是显式 slot 14，显式槽 0..13；不猜 container 0、不加 static 共享 slots；不把
    reserved ring 指针 SetDefault 重绑或当持久 UB。组合修复已实机验证，各子改动未独立因果隔离；
    不扩成所有 SetDefault API 普遍禁用，稳定自有 UB 是另一生命周期方案。详见[图形路线](graphics.md)。
12. **纹理与骨线当前有效组合**：TEX Tegra blocklinear→tight linear→GXM Morton swizzled，BC1／BC3
    块不解压、不改字节；资产只用 `TextureInitSwizzled`，`InitLinear` 已实机 UNSUPPORTED，禁止再作路线。
    骨线用 v53 模拟器接受的 ASSET target-f32／direct node rows、own-vertices pivot、measured-only 55 边；
    69 prim／10512 顶点、2378 活动 slot 误映射已修；禁止 u8 量化、放宽误差或重做 axis-sign 校准。
    详见[纹理路线](textures.md) 与[图形路线](graphics.md)。
13. **主线下一步**：v64 是诊断场景，不是 game boot；下一准备项是核对／恢复现有 RomFS storage 与
    生产 boot 监管（`rt_boot_start` 只完成线程 launch，必须 query `main_finished`、释放 BUSY、
    确认 `RELEASED` 且无 owner／NPDM 再退出）。未实施前不写“已接通”。之后回原版 CG → 可操作菜单。
14. **文档边界**：旧版 graphics／textures／status 原样归档在 `docs/archive/`，只作历史；活动页只留
    当前事实与索引。原始失败 evidence／refs／debug／oldpack／WIP 保留不改判。

## 历史入口

- 代码与文档的逐轮变动：`git log`（提交信息本身是记录）。
- 运行记录、失败输出与实测证据：`docs/evidence/`（不入 Git，本地保留）。
- 3DS 资产格式笔记（已不在主线范围）：`docs/evidence/3ds-formats/`。

# 当前决定

已经拍板、不再重复讨论的条目。历史过程与逐轮失败不在本页，入口见文末。

1. **基准**：只读 `references/MHGURecomp`（`c25f1c88f3acb1eb0d44b15aabf95c0833b20168`），
   复用其 AOT 生成器、runtime 与代码；不重复手写基准已有的原函数。输入是
   `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}` 与 `updated/romfs/nativeNX/`。
2. **系统接口**：Horizon SVC／nnSDK 按 Switch 语义接 VitaSDK 真实能力，句柄映射到真实 Vita 对象。
3. **图形**：不做 NVN 翻译；NVN 入口只作场景提取，渲染用 GXM 自建，shader 本项目自写并离线编 GXP。
4. **纹理**：世界纹理必须压缩（UBC3 直通优先，PVRTC4 兜底）；A8B8G8R8 只用于 UI／字卡／首帧调试；
   ETC1 因 `EXTENDED_FORMAT` 被真机拒绝而不可用。详见[纹理路线](textures.md)。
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

## 历史入口

- 代码与文档的逐轮变动：`git log`（提交信息本身是记录）。
- 运行记录、失败输出与实测证据：`docs/evidence/`（不入 Git，本地保留）。
- 3DS 资产格式笔记（已不在主线范围）：`docs/evidence/3ds-formats/`。

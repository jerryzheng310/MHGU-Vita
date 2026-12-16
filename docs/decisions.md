# 当前决定

> 2026-12-16 交接以 [v320 三件套](mainline-handoff.md) 为准。代码和文档纳入提交，程序、游戏资产、生成头 title_player_gxp.h、日志及私有输入不随本次提交。旧构建产物与可再生成的处理资源在提交后按清单清理。旧版本节点和输出路径仅供追溯。

已经拍板、不再重复讨论的条目。历史过程与逐轮失败不在本页，入口见文末。

1. **基准**：只读 `references/MHGURecomp`（`c25f1c88f3acb1eb0d44b15aabf95c0833b20168`），
   复用其 AOT 生成器、runtime 与代码；不重复手写基准已有的原函数。输入是
   `references/repacks/switch_pack/updated/exefs/{main,sdk,main.npdm}` 与 `updated/romfs/nativeNX/`。
2. **系统接口**：Horizon SVC／nnSDK 按 Switch 语义接 VitaSDK 真实能力，句柄映射到真实 Vita 对象。
3. **图形**：不做 NVN 翻译；NVN 入口只作场景提取，渲染用 GXM 自建，shader 本项目自写并离线编 GXP。
4. **资源与离线（用户最新决定）**：原版 romfs 只作开发机离线脚本输入；PSV 不读取、不挂载、也不构造
   虚拟 RomFS 镜像，不用“索引表在 RAM＋payload 松散文件”绕回。端上只直接读转换后的文件；Switch
   调用协议保留，由 nnSDK／资源加载 HLE 适配直接文件，不恢复 fsp storage。未知或未转换格式明确
   `unsupported`，不假转换／假成功，不把 native BC bytes 当 TEX／ARC 返回 guest。`nn::fs` ABI 已核
   （FileHandle 4 B、OpenFile／ReadFile／GetSize／MountRom），但 ARC／TEX loader／callback 仍 unknown；
   不硬猜对象布局，不新增日志 forward 探针。
5. **纹理**：世界纹理用 BC1／BC3 原始块直通（UBC1／UBC3）；TEX Tegra blocklinear → tight linear BC
   中间态 → GXM 块 Morton swizzled，BC 块不解压、不改字节；资产只走 `TextureInitSwizzled`。
   当前场景 ABGR＋REPEAT；白 RGBA8 只作既有 utility。A8B8G8R8 只用于 UI／字卡／调试；ETC1、PVRTC4、
   InitLinear 是历史候选，不再作为当前路线。BC1／BC3 与 GXM swizzle 组合已固定，不再改路线。
   详见[纹理路线](textures.md)。
6. **预算口径**：真机历史转储的分区 budget 有 256 MiB／112 MiB，**不是当前空闲量**。当前只有
   scanout 显式使用 CDRAM（前／后两个 colour block，各 2 MiB 量级）；纹理、depth、ring 在 main
   mapped，四个 ring 块（VDM／VERTEX／FRAGMENT／USSE）用 NC，HOST 用 cached。driver／PB 约 1 MiB
   的内部成本不能按 0 计。不能用主机 ELF／模拟器推实机 RAM 可装；MSAA 关闭（单点定义在
   `src/platform/vita/render_config.h`）。详见[内存](memory.md)。
7. **内存策略**：现 `os_mem`／kernel 的额度上限与短授予是**现存实现**，未做等价或安全验收。
   返回非 NULL 不代表所请求范围全部真实映射；guest 可见容量必须与真实内存相符。本轮不改 WIP
   allocator、不宣称已修；不按任意巨大请求假授予成功，不加内存探针／新 cache 工程。旧实测与失败
   保留在历史归档，不作为当前规范。
8. **不用通知气泡通道**：`sceNotificationUtilSendNotification` 在本机真机会在模块偏移 `0xd4` 崩溃
   （两次转储同源）。
9. **验收**：代码正确性由父会话审查＋交叉编译／链接／产物检查；功能由用户在实体 PSV 确认。
   不按单个 bug 或函数停点发包装机；不发只阶段日志包。
10. **交付**：程序 VPK 与纯资源 ZIP 分开；用户原始资源不进 VPK；资源根 `ux0:/data/mhxx/data`，
    日志 `ux0:data/mhxx`。
11. **历史**：只保留在 Git 与 `docs/evidence/`；当前文档不重复逐轮流水、旧产物身份与路线反复。
12. **v64 逐 Draw uniform**：每个真实原 Draw 在 program 绑定后各自 ReserveV→写原 MVP16→ReserveF→写原
    tint4→Draw；bone LESS／ALWAYS、gizmo backdrop／每轴各一对；删除提前未消费的预留。default
    container 14 不是显式 slot 14，显式槽 0..13；不猜 container 0、不加 static 共享 slots；不把
    reserved ring 指针 SetDefault 重绑或当持久 UB。组合修复已实机验证，各子改动未独立因果隔离；
    不扩成所有 SetDefault API 普遍禁用，稳定自有 UB 是另一生命周期方案。详见[图形路线](graphics.md)。
13. **纹理与骨线当前有效组合**：TEX Tegra blocklinear→tight linear→GXM Morton swizzled，BC1／BC3
    块不解压、不改字节；资产只用 `TextureInitSwizzled`，`InitLinear` 已实机 UNSUPPORTED，禁止再作路线。
    骨线用 v53 模拟器接受的 ASSET target-f32／direct node rows、own-vertices pivot、measured-only 55 边；
    69 prim／10512 顶点、2378 活动 slot 误映射已修；禁止 u8 量化、放宽误差或重做 axis-sign 校准。
    详见[纹理路线](textures.md) 与[图形路线](graphics.md)。
14. **主线下一步**：v64 是诊断场景，不是 game boot。队列是补齐离线各类型 converter → 定位真实
    ARC／TEX 资源入口与直接文件 HLE → 接原版 boot／CG／声音／菜单；下一正常实机仍是完整原版
    CG → 可操作原版菜单（含音效）。虚拟 RomFS 候选已撤回，archive132 中断无结果，正式最后归档
    仍是 v131；未 SDK 验证前不写“已接通”。
15. **文档边界**：旧版 graphics／textures／status／memory 原样归档在 `docs/archive/`，只作历史；
    活动页只留当前事实与索引。原始失败 evidence／refs／debug／oldpack／WIP 保留不改判。

16. **主线图形＝v64 路线，原生，不允许 NV 转译层**（用户 2026-11-17 拍板，优先于此前“提取受控记录由
    自建 GXM 消费”的宽解释）：渲染主线是 v64 已实机验收的那条——**离线转换原资源 → 端上直读文件 →
    原生 GXM 自建渲染**（自写 shader 离线编 GXP、逐 Draw 各自 uniform 生命周期、资产只用
    `TextureInitSwizzled`）。**NVN 命令流的解码／状态回放（`ngr_renderer.c` 的 CmdRec→GXM 映射）不是主线**，
    按“NV 转译层”对待：冻结、不再扩充，不删除（WIP 保留）。NVN 入口只保留原版协议语义与身份／生命周期，
    使原版可执行继续运行；不承担把 NVN 状态翻译成 GPU 工作的职责。
    技术旁证（不是新结论，是既有实机事实）：`textures.md` 记资产 `InitLinear` 实机 `0x805b0009 UNSUPPORTED`；
    `ngr_renderer.c` 用 `sceGxmTextureInitLinearStrided`（同一 linear 家族，从未实机证明），而 v64 的
    `gxm_scene.c` 用 `sceGxmTextureInitSwizzled` 并已显示原资源。故“修好 WriteTexels 拒收”并不能让该路
    在实机出图。渲染纹理来源是离线转换文件，不是运行时 texel 捕获。

## 历史入口

- 代码与文档的逐轮变动：`git log`（提交信息本身是记录）。
- 运行记录、失败输出与实测证据：`docs/evidence/`（不入 Git，本地保留）。
- 3DS 资产格式笔记（已不在主线范围）：`docs/evidence/3ds-formats/`。

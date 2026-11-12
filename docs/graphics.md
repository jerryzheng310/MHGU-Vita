# 图形路线

## 决定

- **不做 NVN→GXM 逐 API／shader 翻译**：不实现 nvdrv 或 Maxwell GPU 模拟；入口保留游戏可见调用契约，仅提取场景数据。
- **NVN 入口只作场景提取**：游戏里唯一的 NVN import 是 `nvnBootstrapLoader`；477 个 proc 只用来读出
  "要画什么"——几何、纹理、uniform、渲染目标、状态。当前诊断场景不从 NVN 提取，直接读离线 pack。
- **渲染用原生 GXM 自建**：单 pass 前向、少量材质参数、方向光、简单阴影与雾；接受非像素级一致。
- **资产仍用 Switch `romfs/nativeNX`**；shader 项目自写，Cg 离线编 GXP，Vita 上不放编译器。
- **纹理**见[纹理路线](textures.md)：Tegra blocklinear → tight linear → GXM swizzled，BC 块不解压。

## 当前状态

| 层 | 内容 | 状态 |
| --- | --- | --- |
| 场景提取 | NVN 入口 → 本项目 draw list | 未实现；当前是离线 pack 直读 |
| 资源转换 | TEX／MOD／MRL → GXM 可采样格式 | 当前批次 BC1／BC3 已通，见 textures |
| 渲染器 | GXM：depth／blend／alpha／cull／viewport／scissor／RT／draw | `gxm_scene` 56 Draw 全成功；v64 实机显示原资源场景 |
| 材质库 | 每材质族 shader＋uniform 语义 | 未实现；当前只有 5 个 actor 材质批＋43 个地图材质 mesh |
| 呈现 | display queue＋`sceDisplaySetFrameBuf` | 960×544；前后两块 2 MiB CDRAM 颜色面；已实机显示 |

**v64 验收范围**：用户明确“龙、地图和天空贴图都正常了”。这是诊断包里的原资源场景（m24d 五 MOD＋
em071 龙），不是完整游戏的原版 CG／菜单流程；56 Draw 中 55 个原 Draw 各有自己的 uniform pair，
独立 control 1 个不需要 UB。日志与包见 [v64 证据](evidence/vita-native-scene-accepted-v64-v1/README.md)。

## v64 原 Draw uniform 生命周期（实机有效组合）

每个真实原 Draw，在 program 已绑定后：

```c
ReserveV();
write_original_mvp16();
ReserveF();
write_original_tint4();
Draw();
```

固定约束：

- 不把 reserved ring 指针再 `SetDefaultUniformBuffer` 重绑，也不把它当持久 UB。
- bones 的 LESS／ALWAYS 各一对；gizmo backdrop 一对、每轴各一对；删除提前未消费的预留。
- default container 14 不是显式 slot 14；显式槽是 0..13。不猜 container 0，不加 static 共享 slots。
- 不声称 `SetDefault` 必然在 native 取消 reservation；缺少 native 内部直证。
- 独立 control 不需要 UB，不套 helper；真实 SDK rc 用原值，rc0 但指针 NULL 是本地 refusal 1，不伪造 SDK 错误。
- 组合修复已实机验证，但各子改动未独立因果隔离。不要扩成所有 `SetDefault` API 普遍禁用；
  稳定自有 UB 是另一生命周期方案。

## 已确认的 em071 身体骨线拟合方法

用户对**模拟器画面**确认的最后组合：ASSET target-f32、direct node rows、own-vertices pivot、
measured-only 55 条边。用户随后明确 v53 实机也启动失败，日志来自模拟器；此组合不是硬件验收。

1. 权重来自原始 MOD：按 prim 完整 FVF 解出单骨、双骨、四骨布局，覆盖 69 prim／10512 顶点；
   骨索引直接使用 node 行号，不再经 `blocks[id].nodeId` 置换。旧解码的 2378 个活动 slot 曾被这个
   置换错误改号；现保留原始 node 行号，缺失资产权重不用推导表补齐。
2. 保留 float32：输出 C 权重前先转目标 float32，再按 9 位有效数字打印并反读位型；不用 u8 量化替代，
   不放宽误差。
3. own-vertices pivot：每节点取主导权重顶点的位置均值，是诊断 pivot；不等于原解剖关节点，
   也不证明 inverse-bind 已解。
4. 骨线与身体共享姿态链：`pose_i = pose_parent * T(pivot_i - pivot_parent) * R_i`；蒙皮用
   `pose_i * T(-pivot_i)`，骨线端点取同一姿态平移，共用同一 mesh model 变换。
5. measured-only：只画两端都有自身测得 pivot、且非零长度的父子边；当前 55 条。
6. 最后日志的 `variant=7 signs=(---)` 不作用于 own-vertices；不能记成 chain-fit 验收。不再重做
   axis-sign 校准。

v64 龙显示通过不扩为 LMT／原 joints／骨线全部 PSV 验收；原 LMT 未实现，当前动画是 procedural。
UV／texture 不得回猜测 UV、Vflip 或 planar fallback。

## 当前场景与边界

固定 `stage/m24d/a01.arc` 五 MOD（m24a01d、a00、c00、c01、sky），c00／c01 按 SDL mPos／mAngle
放置；43 个地图材质 mesh＋1 个 actor mesh＝44 mesh，46 texture。actor 五材质批共享一条 10512 顶点
skin。天空／远景先画且不写深度，主体双面写深度，已识别 alpha 遮罩后画；每 pass 恢复 program 与深度状态。
当前 46 texture 全部经已映射 staging 的 `base+offset` 走 `InitSwizzled`；白块只作 gizmo utility，
不是资产失败替代。硬件与缓存约定见[纹理路线](textures.md)。

## 能力缺口

NVN 名字清单不是已实现入口数量；实时场景提取与原版流程尚未接通。完整材质库、雾／光照／lightmap、
草 PGRS 未实现；需要的处理以原游戏实际调用与数据为准，不从名字猜功能或提前搭新框架。

## 里程碑

| 里程碑 | 内容 | 状态 |
| --- | --- | --- |
| M1 | 只读清单：纹理格式分布、材质族、uniform 块形状 | 资产侧完成；材质／uniform 侧未做 |
| M2 | debug 场景：角色可操作、持武器、场上有怪，用真实纹理与自写 shader | 诊断场景已显示；原版流程未开始 |
| M3 | CG 音画：解码、按时间戳调度、音频不随渲染帧率变化 | 未开始 |
| M4 | 原版流程：菜单 → 选档 → 建角 → 村庄 | 未开始 |

## 约束

- 不伪造回调、空成功或“能画”的声明；每个里程碑以真实产物与实机结果为准。
- GXM 初始化参数（1 MiB 参数缓冲、DEFAULT 上下文、扩展格式被拒）与缓存约定见[纹理路线](textures.md)。
- 当前已核离线管线通过 `shacc_host.py` 实际执行 SceShaccCg 3.0；项目 CG 编成 GXP，编译工具不进 VPK。
  clean-room profile 覆盖或未验证的反汇编不能用来判定真实 SDK 输出错误。
- 生产与诊断链接分开；轻量诊断 link 不链游戏表／生成代码。

## 索引

[v64 实机](evidence/vita-native-scene-accepted-v64-v1/README.md)、
[逐 Draw 生命周期](evidence/vita-uniform-lifetime-v1/README.md)、
[原 shader 离线核对](evidence/vita-original-shader-audit-v1/README.md)、
[场景整合与 v53 模拟器接受](evidence/scene-native-layout-v1/README.md)、
[骨索引误映射](evidence/switch-mod-binding-v1/README.md)、
[历史归档](archive/README.md)。

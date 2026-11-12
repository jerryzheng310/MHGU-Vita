<!-- HISTORICAL SNAPSHOT: NOT CURRENT INSTRUCTIONS. Original docs/graphics.md before v64 acceptance consolidation. Relative links in the original body resolve from docs/, not docs/archive/. Current route: ../graphics.md. Original SHA256 e11bae6767331d41a1c156657a697ec179e94d8660560490d530a4cdcc8d2d48 -->

# 图形路线

## 决定

- **不做 NVN 翻译**：不模拟 NVN 语义、不实现 nvdrv、不解码 Maxwell shader、不用 NVIDIA 专有特性。
- **NVN 入口只作场景提取**：游戏里唯一的 NVN import 是 `nvnBootstrapLoader`；由此取得的 477 个
  proc（主设备表 `0x1a4126c` 起、第二表 `0x1a40d94` 起）只用来读出"要画什么"——几何、纹理、
  uniform、渲染目标、状态。
- **渲染能力按 3DS／PICA200 级自建**：单 pass 前向渲染、少量材质参数、1～2 个方向光、简单阴影与雾。
  接受"非像素级一致"。
- **资产仍用 Switch `romfs/nativeNX`**：引擎自己加载与上传，不引入 3DS 资产。
- **shader 项目自写**：用 Cg 写固定功能等价物，`open-shacccg` 在主机离线编成 GXP；Vita 上不放编译器，
  不使用预编译私有 GXP，不复制其它项目的 `.cg`／GXP／内嵌程序数组。
- **纹理**：见[纹理路线](textures.md)（格式选择、容量账、UBC3／PVRTC4 的实测状态）。

## 分层与状态

| 层 | 内容 | 状态 |
| --- | --- | --- |
| 场景提取 | NVN 入口 → 本项目 draw list（几何、材质、纹理、RT、状态） | 未实现；477 个名字与槽位已提取并按 GXM 能力分类 |
| 资源转换 | Switch TEX／MOD → GXM 可采样格式与属性 | TEX 解析与 BC1/3/4/5/BC7 解码已实测（`tools/mhxx/switch_tex.py`）；纹理编码线见 textures.md |
| 渲染器 | GXM：depth／blend／alpha test／cull／viewport／scissor／RT／draw | `native_gxm` 承担初始化与 context 所有权；`gxm_menu` 有RT＋shader＋quad＋文字的日志／画面记录，尚无已核来源的PSV成功验收 |
| 材质库 | 每材质族一套 Cg shader＋uniform 语义映射 | 未实现 |
| 呈现 | display queue ＋ `sceDisplaySetFrameBuf` | 960×544；v61实机绿2D控制可见、1024/1024回读匹配，原3D仍黑；v62独立青3D三角可见；v63回归已撤回；v64从v62改原Draw逐次uniform预留生命周期，原场景恢复待实机 |

## 已确认的 em071 身体／骨线拟合方法

用户对**模拟器画面**的确认以最后一次切换为准：**ASSET f32 权重 + own-vertices pivot + measured-only 骨线**。
用户随后明确v53实机同样无法启动，日志来自模拟器；此前“实机确认”的表述错误，不存在本组合的硬件验收。
详见[来源更正与启动失败](evidence/vita-launch-v54-v1/README.md)。
该组合的身体与骨线拟合通过；纹理（含龙体）未通过，不能把本项扩大成整个场景或原版动画已还原。

1. **权重来自原始 MOD**：按 prim 的完整 FVF 解出单骨、双骨及四骨布局，覆盖69 prim／10512顶点。
   骨索引直接使用 node 行号，不能再经 `blocks[id].nodeId` 置换；非零影响以原始浮点权重判断。
2. **保留 float32 精度**：u8兼容表不参与资产蒙皮；输出 C 权重字面量前先转换成目标float32，
   再以9位有效数字打印，并按float32位型反读校验。避免double先截成9位造成1 ULP差异。
3. **own-vertices pivot**：从同一份正确骨索引／权重与打包顶点中，取每节点主导权重顶点的位置均值。
   这是可用的诊断 pivot 方法，不宣称均值就等于原始解剖关节点或已解出的inverse-bind。
4. **骨线与身体共享姿态链**：`pose_i = pose_parent * T(pivot_i - pivot_parent) * R_i`；
   蒙皮使用 `pose_i * T(-pivot_i)`，骨线端点取该节点姿态的平移。两者使用同一mesh model变换，
   不再单独旋转／镜像骨线来追身体。
5. **measured-only**：只画两端拥有自身测得pivot、且非零长度的父子边，避免继承点被误画成独立关节。
   本次日志最后状态为55条边、过滤开启；权重覆盖为10512/10512。

最后日志仍有 `variant=7 signs=(---)`，但 **own-vertices 分支并不应用这个轴符号变体**；
不能将此验收记成chain-fit variant7通过。当前已固定该组合并移除其他交互式绑定诊断切换。
右摇杆环绕、L/R缩放镜头、CROSS静止／动作对比、L+R+START退出；L/R不再切骨架变体。
动作仍是明确标记的 `procedural`，LMT原版动作另行解决；推导权重只作为历史备选保留。

当前场景以m24d/a01五MOD为静态主体，c00/c01读取SDL位置；原生FVF的UV0与MRL主色表逐项绑定，
Switch BC块离线去Tegra块序后，再转GXM块级swizzle；GPU从mapped staging采样，资产只使用InitSwizzled，失败不换白块。
天空／远景先画、不写深度；主体写深度；已识别alpha遮罩后画。
可玩核心包围盒仅用于镜头与统一缩放，不是已解的原版区域边界；草、完整环境与材质效果未还原。
Scene57实机虽有持续CPU计数、无新SDK报错，用户仍确认整屏纯黑，不能据此声称已呈现。
Scene58两块CDRAM交接查询匹配，但f0/f60各576实际GPU采样仍为CPUclear，不能视为颜色写入成功。
Scene59仅四个context ring改UNCACHED、HOST不变，并撤回显式opaque／启动blackout覆盖；stencil／clip猜测性写入不交付。
v59 PSV仍全黑，但正常显示的模拟器同报576清屏采样，不能以此单独证明实际无光栅输出。
用户已授权v60在BACK提交前用GPU填32×32绿色控制块并回读，另记天空CPU uniform；不是原版UI或场景通过。
v60实机Fill返回805b0009，标记被禁用；天空CPU uniform正确，但正向校准尚未成立。v61只将Fill改typed ABGR、Copy不变。
v61实机已看到绿块且1024/1024绿色回读匹配；该控制缓冲的GPU转移／回读／实际显示闭环成立，原3D仍黑。
用户批准v62在同一完整scene增加独立无uniform／纹理青三角；两份自写CG离线编译，原55Draw／原shader／资产／相机不改。
实机已确认该青三角与绿块均可见，且左上采样读回FFFFFF00，说明独立无uniform／纹理的3D写入与显示成立；原场景仍不可见，不扩大成全帧零像素证明。
v63未核实容器语义即按0/default分支改绑定，实测mvp/tint均14被我方guard拒绝，第一帧SCENE FAILED，属新增回归。
该helper、自有UB尾页与中心控制已全部撤回；v64以恢复v62为基线，只把原55Draw统一到每次各自Reserve→写→Draw，
骨线双遍、gizmo每轴各一对，不再共享／提前覆盖预留，不重绑或映射container，无新buffer／shader／标记。
原shader实际重编与内嵌字节精确相同，sampler0匹配；无证据因此换shader。生命周期候选不是已确认黑屏根因，待PSV场景结果。
见[逐Draw生命周期](evidence/vita-uniform-lifetime-v1/README.md)、[离线核对](evidence/vita-original-shader-audit-v1/README.md)、[v63回归撤回](evidence/vita-uniform-path-v1/v63-regression-capture-v1/README.md)、[独立3D控制](evidence/vita-triangle-calibration-v1/README.md)、[校准包](evidence/vita-calibration-v1/README.md)、[颜色采样](evidence/vita-raster-hardware-v1/README.md)、[交接](evidence/vita-black-frame-v1/README.md)及[UBC修正](evidence/vita-ubc-hardware-v1/README.md)；
[场景整合证据](evidence/scene-native-layout-v1/README.md)保留最初UV／材质／SDL来源。

证据：`evidence/scene-native-layout-v1/accepted-v53-capture-v1/aot.log`及同目录`accepted-state.json`，
来自用户提供的`debug/aot.log`实际字节；[原始权重研究与失败记录](evidence/switch-mod-binding-v1/README.md)保留不改判。

## 能力缺口

477 个 NVN 名字按 GXM 能力分类 **A 229／B 157／C 89／U 3**（证据
`docs/evidence/static-native/engine-entry-chain-v1/aot-nvn-gxm-classification-v1/`）。
C 类整体绕过：bindless 句柄与池、compute、transform feedback、storage buffer、ZCull、tiled cache、
coverage modulation、logicOp、channel mask、native window。若游戏用 GPU 做蒙皮／剔除／粒子模拟，
需要 CPU 侧等价实现。

## 里程碑

| 里程碑 | 内容 | 状态 |
| --- | --- | --- |
| M1 | 只读清单：纹理格式分布、program／材质族数量、uniform 块形状 | 资产侧完成（14,511 arc／258,272 成员／越界 0）；材质与 uniform 侧面未做 |
| M2 | debug 场景：角色可操作、持武器、场上有怪，用真实纹理与自写 shader 渲染 | 未开始；GXM 管线已由探针打通到 Draw |
| M3 | CG 音画：解码、按时间戳调度、音频不随渲染帧率变化 | 未开始 |
| M4 | 原版流程：菜单 → 选档 → 建角 → 村庄 | 未开始 |

M2 的通过标准：角色能移动／攻击、武器与怪物可见、贴图与颜色不错乱、无持续崩溃；不要求与 Switch
版像素一致。M3／M4 按原版 UI 与音画由用户实机确认。

## 约束

- 不伪造回调、空成功实现或"能画"的声明；每个里程碑以真实产物与实机结果为准。
- GXM 初始化参数（1 MiB 参数缓冲、DEFAULT 上下文、扩展格式被拒）见[纹理路线](textures.md) 与
  `src/platform/vita/native_gxm.c`。
- `open-shacccg` 只作离线编译器，工具链不进 VPK。

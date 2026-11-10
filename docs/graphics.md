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
| 渲染器 | GXM：depth／blend／alpha test／cull／viewport／scissor／RT／draw | `native_gxm` 承担初始化与 context 所有权；`gxm_menu` 已在真机跑通 RT＋shader＋quad＋文字 |
| 材质库 | 每材质族一套 Cg shader＋uniform 语义映射 | 未实现 |
| 呈现 | display queue ＋ `sceDisplaySetFrameBuf` | 探针路径已在真机使用（960×544） |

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

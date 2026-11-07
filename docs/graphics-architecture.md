# 图形路线：3DS 级渲染能力 + Switch 资产

本页是图形方向的唯一规范。历史证据留在 `evidence/`，不在此页重复。

## 决定

- **不翻译 NVN**：不模拟 NVN 语义、不实现 nvdrv、不解码／反编译 Maxwell shader、不使用任何 NVIDIA 专有特性。
- **NVN 入口只作场景提取**：游戏是原始 ARM 指令，唯一 NVN import 是 `nvnBootstrapLoader`；由此取得的 477 个 proc（两张表：主设备表 `0x1a4126c` 起、第二表 `0x1a40d94` 起）只用来读出"要画什么"——几何、纹理、uniform、渲染目标、状态。
- **渲染能力按 3DS／PICA200 级别自建**：单 pass 前向渲染、少量材质参数、1～2 个方向光、简单阴影与雾。接受"非像素级一致"。
- **资产仍用 Switch `romfs/nativeNX`**：引擎自己加载与上传，内容与 MHGU 一致；不引入 3DS 资产。
- **shader 项目自写**：用 Cg 写 TEV 风格的固定功能等价物，用 open-shacccg 在主机离线编成 GXP；Vita 上不放编译器，也不使用预编译私有 GXP。
- **纹理离线预转 ETC1**：GXM 只有 U8／U16／F16／F32／ETC1／YUV，没有 DXT／BCN／ASTC／BC7。

## 分层

| 层 | 内容 | 状态 |
| --- | --- | --- |
| 场景提取 | NVN 入口 → 我们的 draw list（几何、材质参数、纹理、RT、状态） | 未实现；477 名字顺序与槽位已提取 |
| 资源转换 | Switch 纹理 → ETC1（离线）；顶点/索引格式 → GXM 属性 | 离线转换器未实现 |
| 渲染器 | GXM 前向渲染：depth／blend／alpha test／cull／viewport／scissor／RT | 仅资源与 context 所有权层已提交（`src/platform/vita/native_gxm.[ch]`） |
| 材质库 | 每材质族一套 Cg shader（TEV 等价）＋ uniform 语义映射 | 未实现 |
| 呈现 | GXM display queue + SceDisplay 翻页 | 未实现 |

## 已知能力缺口

477 个 NVN 名字按 GXM 能力分类：**A 229／B 157／C 89／U 3**（见 `evidence/static-native/engine-entry-chain-v1/aot-nvn-gxm-classification-v1/`）。C 类整体绕过，包括 bindless 句柄与池、compute、transform feedback、storage buffer、ZCull、tiled cache、coverage modulation、logicOp、channel mask、native window。若游戏用 GPU 做蒙皮／剔除／粒子模拟，需要 CPU 侧等价实现。

## 当前产物

- 实验 VPK v2（带文件日志，**未上机**）：`build/vita-vpk/experimental-v2/MHGU-Experimental2.vpk`（75,389,524 字节，SHA-256 `f06b8f1a45266a38b965e53b0606822903dedc305a6251baf256218e0545231e`）；入口每行记录同时写 `ux0:data/mhxx/aot.log`。图形未实现，预期停在 NVN／VI 边界。
- 资源包 v2（仅 exefs，可上机）：`build/vita-res-pack/MHGU-Resources-v2.zip`，16,123,950 字节，SHA-256 `541411a44476d000969dfa7b6de3b1f4c17ede8cfd29e45ec1e6a2df857b2627`；含 `data/{main,sdk,main.npdm,rtld,subsdk0}` 与 `data/romfs/`、`save/`、`sdcard/` 空目录，解压到 `ux0:/data/mhxx/`。**romfs 未包含**（nativeNX 原始大小 12,311,983,212 字节），需单独决定是否打包。
- 实验 VPK v1（历史）：`build/vita-vpk/experimental-v1/MHGU-Experimental.vpk`（75,390,753 字节，SHA-256 `5df9a71b7fe02a829df3aaab4667d7632e3d9bf39d41eb1bb971d4a0eabfa492`）——由现有 production ELF 打包，**图形未实现、无文件日志、未上机**。预期在 NVN／VI 边界停住。
- M1 静态清单（第一批）：14,511 个 ARC 容器、258,272 个条目（v17），0 解析失败；类型魔数待映射。

## 里程碑

- **M1 只读清单**：统计实际使用的纹理格式分布、program／材质族数量、uniform 块形状与更新方式；产出可核对的清单，不改代码。
- **M2 debug 场景**：进入一个场景，角色可操作并持有武器、场景中有怪物；用真实 ETC1 纹理与自写 Cg shader 渲染，验证 uniform 逆向正确。不要求 CG／菜单／UI。
- **M3 CG 音画**：影片解码与音画同步，接 GPU 呈现。
- **M4 原版流程**：菜单 → 选档 → 建角 → 村庄。

## 验收口径

M2 通过标准：角色能移动／攻击、武器与怪物可见、贴图与颜色不错乱、无持续崩溃；不要求与 Switch 版像素一致。M3／M4 按原版 UI 与音画由用户实机确认。

## 约束

- shader 必须项目自写，不复制其他项目的 shader 或 GXP；`open-shacccg` 只作离线编译器，工具链不进 VPK。
- 纹理转换离线完成，运行时只上传 ETC1；ETC1 采样需要 GXM 扩展格式初始化标志（现有 provider 目前只接受 `SCE_GXM_INITIALIZE_FLAG_DEFAULT`，后续需按此项调整）。
- 不伪造回调、空成功实现或"能画"的声明；每个里程碑以真实产物与实机结果为准。

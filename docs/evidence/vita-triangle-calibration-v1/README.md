# Scene62：独立最小3D三角形校准

## 授权与已知事实

用户在v61实机看到右上绿色块，两个1024像素控制回读全绿、哨兵0。
GPU transfer写入、该控制块回读与实际显示形成正向闭环；原3D场景仍全黑。
用户随后明确批准新增项目自写shader及编译头的最小3D对照，不是原版UI／游戏验收。

## 唯一新增3D控制

- 左上角64×64像素范围内的一枚青色三角形，clip-space POSITION直接传出、FS常量(0,1,1,1)，无纹理／矩阵／uniform。
- 两份项目自写CG永久保留在`src/platform/vita/shaders/calibration_tri_{v,f}.cg`。
  父经现有离线SceShaccCg3.0实际编译VS240 B／FS220 B，diagnostics均[]；无第三方CG／GXP输入。
  新`calibration_tri_gxp.h`仅字节嵌入两份输出，hash和字节反读核对见`gxp-header-v1`、`shader-identity-v1`。
- 复用既有12KiB overlay空位：vertex512..584、index592..598；背景末492、白tile起4096，全部按宏计算不重叠。
  不新建内核memblock／mapping；新program会消耗原patcher arenas，不把它说成零资源成本。
- 原sky／actor／stage／bones／gizmo以及green fill／copy函数均逐字保留。完整scene中，gizmo后、EndScene前增加一次Draw：55→56。
  不做独立phase、不跳过原draw、不改相机／原shader／原资产／stencil／region／clip／PB／ring配置。
- 只为自身pass设置ALWAYS与不写深度，结束后还原原VP／FP与正常depth配置；原stream由下一帧各draw自己设置。
  新helper不reserve uniform、不绑定texture。frame0/60单独记录真实tri init／stream／Draw状态和地址。
- init/layout失败仅禁新control，绿控制仍按原路径请求；实际stream/Draw错误走现有abort，不能保证GPU报错后照常发布。
  teardown新增program释放只有rc0才清pointer；失败保留ptr／patcher及host/UBUF/VUSSE/FUSSE至process exit，不新造UAF。

## 观察与结论边界

同ID覆盖安装、退出旧程序后运行约10秒，观察：**右上绿色方块、左上青色三角形**，无论结果均回传v62完整日志。

- 两者可见：独立无uniform／纹理的3D通道有正向证据，仍不能验收原55draw、原shader的数据绑定或游戏流程。
- 只有绿：原2D转移／呈现仍通，但不能直接判原shader有错；新program、公共3D状态、完整scene负载／PB存储仍可能。
- tri init disabled或SDK错误：按真实阶段判断，不把未执行Draw记为成功，不把新控制缺失当原shader失败。
- 原576采样的左上8×8窗落在新三角形内部，若控制确有覆盖它会改变；因此不能将其新颜色归给原sky成功。

## 正式证据与原始失败

| 目录 | 结果 |
| --- | --- |
| `vertex-compile-v1`、`fragment-compile-v1` | rc0，真实SDK compiler3.0，空diagnostics |
| `gxp-header-v1`、`shader-identity-v1` | rc0，新头与本项目GXP逐字一致 |
| `source-contract-v1` | **rc1保留**：函数提取regex不能匹配含分号的函数体，未证明源码改变 |
| `source-contract-diagnosis-v1`、`source-contract-v2` | 父停构建定位并单独GO更正检查表达式；七个原helper逐字相同，无源码补改 |
| `archive-v1`、`link-v1`、`elf-create-v1` | rc0，414对象／entry零警告，轻量仅三个图形对象 |
| `make-fself-v1` | **rc1保留**：父写错VELF输入路径，无该文件，不是源码／链接失败 |
| `self-path-diagnosis-v1`、`make-fself-v2` | 父核对正确成功VELF，并在全新experimental-v103生成SELF；旧v102／失败不清理，不复用失败产物 |
| `vpk-v1`、`artifact-inspect-v1` | rc0，ZIP CRC、内eboot一致、SFO仅TITLE/STITLE变更，ID不变 |

LSP仅1文件确认无error、3文件超时未确认；不声称四文件LSP均通过。独立严格Vita交叉编译通过。
完整v56 asset blob SHA保持`d1ccec9f…`且ELF内逐字包含；两个新GXP也实际包含在ELF，原GXP／生成header／工具未改。
原始CG创建、计划、集成报告、源与ELF／归档hash见`final-receipt-v1/`。

## 产物

- `build/vita-vpk/experimental-v103/MHGU-Scene62.vpk`，12,561,012 B，TITLE_ID `MHGU00071`。
- SHA-256 `1c8a8f99e74a7c767ae9704a8a749cb8e2b108b98a835e53689055e62cca3b59`。
- 原SFO来自实际Scene61 ZIP；SELF使用成功生成的v102 VELF，最终包与SELF独立写入v103。
- 详细结果：`artifact-inspect-v1/summary.json`。

## 后续PSV正向结果

用户已确认青三角与绿块可见；两次56Draw均0、左上64采样为FFFFFF00、右上1024绿色/sentinel0。
见[原始实机记录](capture-v62-v1/README.md)。**独立无uniform／纹理的最小3D控制通过，原场景仍全黑**。
后续只收敛原顶点矩阵／defaultUB或片元varying／texture／tint路径；CG／菜单、原55Draw等交付节点不改判。
本段更新出包时的待验状态，不改写任何旧失败或将校准扩大为游戏验收。

# Switch MOD 原始绑定研究

状态：初始只读研究与后续实施证据并存。原始研究时 HEAD 为 `f407ffdcfab9e829d0d5ebf17930f0197b6b1ba1`；当前实现及主机验收见第7节。推导权重仍保留为备选，不把主机通过写成实机形变通过。

## 1. 已由父会话复算的错误

`source-check-v1/` 是经 `tools/mhxx/evidence_run.py` 单次执行的原始证据，child rc **0**。输入 MOD SHA-256：

`4d1ac800264c87783b7bee81aaf417d02b8c79d790ac153d18f8a2f8b235240f`

- 69 prim，10512 顶点。
- 旧解码器覆盖的 stride20 / 0xC4 共 1468 顶点、2378 个非零权重槽。
- `mod_skin.parse_blocks()` 中 `blockIds` 已是 node 行号；`blockIndices` 才是全局 block 行号。
- `ubc_pack.load_skin_tables()` 却把 raw node id 再经过 `blocks[id].nodeId` 映射。
- **2378/2378 非零槽均被改为错误的 node 行号**。不是只有缺失的 9044 个顶点存在问题。
- 原始 prim5 首顶点 id=30、weight=255；其 block 组 node 集包含30，但组的全局 block 行是11..17。不能把30当作全局 block 行索引。

源文件：`tools/mhxx/mod_skin.py` 的 `parse_prims/parse_blocks/decode_skin`、`tools/mhxx/ubc_pack.py` 的 `load_skin_tables`。行号以研究 HEAD 为准，重点原文与 raw bytes 已在 stdout 保存。

## 2. “9044 个顶点没有权重”结论应废弃

两轮子代理分别检查了顶点字节、游戏 IA 声明及不同格式的重合顶点。结果不是丢失权重，而是解析器只认一种相邻 u8 布局。

初次子代理普查如下；后续父会话已用 `em071-raw-report-v2/` 全量复算通过（rc0），并用独立的family数量、非补值分量与部分family的block集合约束，不只依赖权重和为1：

| 布局族 | prim | 顶点 | 字段 |
| --- | ---: | ---: | --- |
| 单骨 | 16 | 666 | joint@6；权重隐含1 |
| 双骨 | 12 | 1241 | w0=u16@6/32767，w1=1-w0；joint 根据完整FVF为u16或f16 |
| 4×u8 | 12 | 1468 | joint@8..11，weight@12..15/255 |
| 混合定点/f16四骨 | 29 | 7137 | joint@16..19；w0=u16@6/32767，w1/w2=f16@24/@26，w3=1-sum |
| 合计 | 69 | 10512 | 不再需要根据“没有 u8 四元组”断言无绑定 |

分派应使用 prim+0x14 的完整 FVF（现工具名 `unk14`），不能仅用 vtype 或 stride：

- 单骨：`B0983013/D877801B/707FB01C/A8FAB018`。
- 双骨：`DB7DA014/1B9A2021/A013501F/B3921020`。
- 4u8：`0CB68015`。
- 混合四骨：`64593025/CC510026/77D87024`。

非4u8权重应保留原始浮点精度；直接round到255可能掩盖f16残差，且不必要地改变原版权重。

### 249 顶点争议

第一轮一份报告把 `DB7DA014` 的3prim/249顶点标为静态；另一份报告解为双骨。第二轮用本游戏 MFX 声明重新检查，不采用第三方 importer 的静态标签：

`references/repacks/switch_pack/updated/romfs/nativeNX/system/app_shader/AppShaderPackage.mfx`

MFX SHA-256：`2b80892da570f42b38dfe46b31234503af3d593eb634da10109c37534ac36627`。

`IASkinBridge2wt` @0x30e4，stride16，四个属性：

```
Position @0   packed low16=1940
Weight   @6   packed low16=0940
Normal   @8   packed low16=0ac0
Joint    @12  packed low16=1100
```

父会话已从原始字节复读此声明（见 `ia-and-weights-v1/stdout.bin` 的第一行）。子代理进一步报告249/249顶点按该布局合法，296/296非零骨槽落在本prim的node集内，并有跨格式同坐标权重对照。MFX里未发现FVF值到IA记录的直接查找表；当前是声明布局与MOD字节的匹配，不是原游戏调用点级追踪。

## 3. 144 B block 的角色

多路报告一致：它是每prim按node分组的包围数据，含球/AABB/OBB候选基与范围，不是逐顶点权重，也不是可直接套用的骨骼inverse-bind。

- 表起点为 `sectionOffset[2] + primCount*48`。
- 每prim的组起点是前序 `blockCount` 累和。
- block+0是node行号，不是稀疏的node.id，也不是另一层palette。
- 同一node在不同prim的block拥有不同3×3基；因此不能把该基视作唯一的骨骼rest旋转。
- `ext`的精确几何语义及碰撞/剔除消费者尚未由游戏调用点证明；不把“疑似碰撞OBB”写为完整格式规范。

因此正确顺序是先解顶点声明里的原始权重，再用block做独立一致性检查，而不是从block盒反推权重。

## 4. 原始关节空间的候选解

第二轮矩阵研究提出：令 `S` 为矩阵表公共缩放，`k=S/128`，`W_n`为第二组矩阵的末行平移，则在现有 `v=s16/256` 顶点空间里，可用

```
p_n = -W_n / k
```

替代逐轴bbox拟合。子代理报告em071/em017/em027分别56/56、32/32、49/49个关节落在mesh范围，并用骨包围半径与block局部坐标作交叉证据。

**尚未接受为生产已证结论**：第一轮与第二轮对第二组矩阵作用空间、整体符号的表述存在差异；第二轮报告中的齐次矩阵写法亦需把单位与乘法约定统一后复核。仅“落在bbox内”不能证明正确绑定。落地前应明确：

1. 顶点、关节点、inverse-bind各自单位及行/列向量约定；
2. 非root骨的局部坐标闭合，以及同坐标跨格式顶点在原始权重下的相同rest结果；
3. mesh与pivot通过同一个model变换，不能只镜像骨线；
4. MOD静止矩阵不等于LMT动作已解码。原版动画仍是独立课题，程序化摆动必须继续标为procedural。

## 5. 父会话验证状态与失败保留

| 尝试 | 结果 | 覆盖 |
| --- | --- | --- |
| `source-check-v1` | child rc0 | 1468顶点的2378非零槽错误重映射、若干prim原始字节、MFX原始记录 |
| `ia-and-weights-v1` | **child rc1，未重试** | MFX双骨声明成功读出；全量计数前失败 |

第二次尝试的脚本误用header键 `nodeCount`，取得None，随后`n < None`触发TypeError。不是资产解析已失败，也不能写成全量验证通过。`started.json/result.json/exit.txt/stdout.bin/stderr.bin`全部保留；修正与新运行另行授权。

## 6. 初次研究时的实施建议（历史状态）

- 修正node索引消费，移除 `blocks[id].nodeId` 二次置换。
- 按完整FVF解单骨/双骨/四骨，保留浮点权重；未知FVF显式拒绝或进入标记清楚的近似备选，不默认为static。
- 原始绑定成为优先路径；现有最近两骨推导权重只作为可显式选择的备选，不能混称资产权重。
- 原始pivot空间确认后替代bbox-fit；不要同时改变未解LMT以免混淆变量。
- 初次研究时没有改代码、重新生成skin JSON、交叉编译或发新包，不声称原版绑定已在PSV验收。

## 7. em071 资产权重实现与主机验收

### 实现范围

- `mod_skin.py`按完整FVF白名单读取全部69prim／10512顶点；未知FVF明确拒绝，不推广到未研究模型。
- `ubc_pack.py`直接消费node行号，去掉`blocks[id].nodeId`二次置换；完整资产覆盖是硬门。输出float32权重表，原0..255表仅作兼容桥，不能替代原始浮点输入。
- runtime默认`ASSET f32`；`SELECT`切到独立的全量`DERIVED`备选，日志明确区分来源。缺失／不完整资产表会记录REFUSED，不在资产行内悄悄补最近骨权重。`CROSS`回到静止姿态；原有相机、骨架变体和退出按键保留。
- pivot仍为chain-fit variant7，动作仍标为`procedural`，**没有把原始pivot／inverse-bind或LMT动作宣布为已解**。
- 旧`scene_preview.py`的u8蒙皮预览未同步到新f32默认路径，本轮不拿它证明新runtime的形变或性能。

### 失败不改判

- `ia-and-weights-v2/`：修正header键后，em071布局已读取；随后em001的未知FVF `0x14D40022`使命令rc1。经用户另行GO，范围收敛到em071，没有把该失败改成成功。
- `em071-lint-v1/`：5项lint导致rc1；按另次GO修复后，`em071-lint-v2/`、`em071-lint-v3/`为新尝试rc0。
- `em071-pack-v1/`：float32位型反读在row267失败，rc1。`f32-serialization-diagnosis-v1/`定位到185个字面量的1ULP差异：double `128/255`直接`.9g`会得到另一float32；`fmt_weight_f32`先转目标float32再输出9位，未放宽位型比较。`f32-literal-check-v1/`的42048个分量全部位型一致，随后`em071-pack-v2/`为新尝试rc0。
- 子代理修改中的partial与后续fresh快照均保留；快照在`build/vita-skin/original-binding-v1/`，目录内manifest记录实际SHA-256和mtime，不用Git内容冒充修改前字节。

### 通过证据（每次均由父经evidence_run单次执行）

| 证据目录 | child rc | 结论 |
| --- | ---: | --- |
| `em071-raw-report-v2` | 0 | 12个FVF、69prim、10512资产顶点，直接node行号；mixed的微小残差组外slot仅作信息，不伪造block硬匹配 |
| `em071-skin-json-v1` | 0 | 完整skin JSON生成 |
| `f32-literal-check-v1` | 0 | 42048个权重分量序列化后float32位型一致 |
| `em071-pack-v2` | 0 | asset/derived/unknown=10512/0/0；反读10512行f32及索引一致；44mesh／42纹理、0截断 |
| `em071-archive-v1` | 0 | 真正Vita目标编译414对象；`host-acceptance-v1`检查414个compilerRc均0，warning行0 |
| `em071-link-v1` | 0 | VitaSDK真实链接rc0，不表示原版流程可运行 |
| `vita-elf-create-v1`、`vita-make-fself-v1`、`em071-vpk-v1` | 0 | SELF转换与诊断打包完成 |
| `vpk-inspect-v1` | 0 | ZIP CRC通过、内嵌eboot与磁盘相同、stamp与两类权重来源闸门存在、TITLE_ID未变 |

当前安装产物：`build/vita-vpk/experimental-v93/MHGU-Scene53.vpk`，87,386,095 B，SHA-256 `e10a286052e451510e49505ba8522a1b0a2bc99eabf6a85fef2a36335f29d00a`，TITLE `MHGU Vita Scene Probe53`、TITLE_ID `MHGU00071`。

场景blob仍为17,498,112 B，SHA-256 `a2132569bd459422839125d678edbd0d1d9415be2d16fca26fda3425b52b0dd4`；新增f32权重在生成头文件中，不改变纹理／几何blob字节。

**实机待验**：需观察默认`source=ASSET f32 (direct node rows)`及`coverage 10512/10512`、身体是否随骨架形变、`SELECT`备选对比与`CROSS`静止对比。顶点移动计数只作诊断，不能替代绑定质量验收；不要求每个动画时刻所有顶点都非零移动。

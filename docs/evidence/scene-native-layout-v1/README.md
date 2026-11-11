# 原生布局场景：实施与验收边界

## 模拟器画面已确认的绑定（来源更正）

用户已明确：v53实机也启动失败，现有日志由模拟器生成，实机没有日志。
此前把这些记录称为硬件验收是错误的。Scene54点图标立即C1-14738-3，二次黑屏关机，停止重复启动。
见[启动失败与来源说明](../vita-launch-v54-v1/README.md)。原始日志／metadata保留不改写。

用户提供的原始日志及最后状态保存在 `accepted-v53-capture-v1/`。最后在模拟器画面认可的组合：

- ASSET f32，直接node行号，权重覆盖10512/10512。
- own-vertices pivot：来自同一份正确索引／权重及顶点的主导权重质心。
- measured-only骨线开启，55条边。own-vertices不应用日志里残留的variant7轴符号。
- 身体／骨线拟合由用户在模拟器画面中确认；不是实机验收，不是chain-fit验收，也不是原始关节点或LMT动作已证明。

该配置已固定，删除其他绑定诊断切换。右摇杆环绕，L/R缩放镜头，CROSS静止／程序化动作对比，
L+R+START退出。推导权重只留作历史备选，缺失资产权重不会偷偷用它补齐。
方法见 `../../graphics.md`；旧索引误映射与float32序列化原始失败保留在 `../switch-mod-binding-v1/`。

## 旧版纹理错误与本次修正

1. 龙原先被强制贴`em071_02_BM`。现在按MRL材质绑定`em071_01/05/02/07/04_BM`，身体是`_01_BM`。
   五个材质批次共用同一条动态10512顶点蒙皮流，不是只让一个材质动或把整只龙重复画五遍。
2. 旧UV启发式会读到骨编号、法线或附加UV。现在用完整FVF匹配游戏MFX声明的UV0 f16×2，
   无翻V、无球面／planar重写；负坐标与大于1的坐标保留。
3. 17个无UV bridge prim／1727顶点只从主色indices省略，原顶点、权重、own-pivot计算仍保留。
   这些prim的1527三角形在只读研究中均为零面积，顶点有可见网格对应；具体辅助pass名称未证明。
4. TEX的BC数据是Tegra blocklinear，不是GXM线性数据。离线去块只搬BC1/BC3块，不解码重编码。
   完整mip表按512B GOB padding验证，GOB内部为16B sector位序；log2 block-height基准4逐mip收缩。
   此参数是本批资源的内容验证结果，不是TEX头显式携带的全游戏通用结论。
5. GXM只按线性描述符采样已去块数据，场景REPEAT代替CLAMP；ABGR保留alpha。
   不透明身体不会因alpha/gloss通道被当透明；本批body texture的flags=0，正式检查确认走opaque。
   只对已识别BC3白色alpha遮罩混合，完整材质alpha规则仍未实现，BC1 cutout未启用。

相关源码：`tools/mhxx/{vertex_layout,mrl_bind,tex_blocklinear,scene_layout,ubc_pack}.py`、
`src/platform/vita/gxm_scene.[ch]`、`aot_main.c`。

## 区域组成与坐标

固定 `stage/m24d/a01.arc`，不再按“最大MOD／最大ARC”随机选区：

| 部件 | 放置 |
| --- | --- |
| m24a01d 主地形 | 原始world坐标 |
| m24a01d-a00 | SDL mPos=(0,0,0)，mAngle=0 |
| m24a01d-c00 | SDL mPos=(-1820,-225,4127) |
| m24a01d-c01 | SDL mPos=(2790,144,-3887) |
| m24a01d-sky | 原始world坐标 |

五MOD的主色静态几何全部接入；Scene_Material无sheet的1prim／145顶点／163三角形记录为非主色排除，
不把原始资产删掉。当前43个地图材质mesh＋一条actor mesh，五个actor批次，合计44mesh／46纹理，零截断。
地图主色顶点82557、三角形97287；73个地图主色prim使用原生UV0。

巨大sky07的bbox不再决定地形归一化。可玩核心bbox用于镜头／统一缩放，是framing策略，
不是已经解出的原版区域精确边界；背景与各部件仍共享world变换，不逐块拉伸。

SDL cameraCheckPos=(2280,0,1600)仅作地面探针种子；实际三角形命中y=-44.4594793。
审查发现并修掉了raw-stage／model空间混用：探针位置必须先经stage_model再放置actor。
正式生成计算的脚底与model-space地面点为(-0.0610108081,0.1653090823,0.0360429294)，
误差`6.938893903907228e-18`；actor model bbox与stage model bbox相交。
model反读维持原绝对1e-6门槛，float32权重反读维持位型精确比较，没有放宽来绕过错位。

天空／远景先画且不写深度，主体双面写深度，已识别alpha遮罩后画；每pass恢复程序／深度状态。

## 父会话正式证据

所有下列命令均由父会话通过`tools/mhxx/evidence_run.py`执行，新目录单次运行，不复用失败记录。

| 目录 | child rc | 内容 |
| --- | ---: | --- |
| `native-uv-source-v1` | 0 | 14个FVF逐个核对MFX Position／UV0声明；actor52 UV prim／8785顶点，其余17 bridge／1727 |
| `enemy-mrl-v1`、`stage-mrl-v1` | 0 | 主色材质绑定报告 |
| `tegra-bc-source-v1` | 0 | 当前两包51张BC1/BC3、487mip，padded大小／偏移唯一性／边界一致 |
| `bc-helper-block-preservation-v1` | 0 | 去块前后实际图像BC块集合一致，未改动／遗漏压缩块 |
| `bc-blockheight-content-v1` | 0 | body／sky05／kusa01的跨mip相关性cap4约0.97–0.98，cap5约0.02–0.10；不只用双射证明参数 |
| `helper-lint-v1` | **1** | slots排序与有限数判断写法；失败保留 |
| `helper-lint-v2` | 0 | 单独授权修复后的新尝试 |
| `sdl-helper-check-v1` | **1** | 父探针把tuple返回值当dict，位置本身已读出；失败保留 |
| `sdl-helper-check-v2` | 0 | 修正探针后的新尝试，c00/c01位置与cameraCheckPos匹配原始SDL |
| `native-scene-lint-v2` | 0 | 全部相关Python源码lint |
| `native-scene-pack-v1` | 0 | 新目录生成、actor落点空间硬门、全部batch／索引／纹理／f32表反读通过 |
| `native-scene-archive-v1` | 0 | Vita目标414对象；`vpk-inspect-v1`复核compilerRc全0、warning行0 |
| `native-scene-link-v1` | 0 | 真实VitaSDK链接 |
| `vita-elf-create-v1`、`vita-make-fself-v1` | 0 | SELF转换 |
| `native-scene-vpk-v1`、`vpk-inspect-v1` | 0 | VPK闸门／ZIP CRC／内嵌eboot与磁盘一致／SFO TITLE_ID不变 |

当前包：`build/vita-vpk/experimental-v94/MHGU-Scene54.vpk`，88,313,604 B，
SHA-256 `d2f0fe0cc70aa3c86678bd4b6e1f62d591ceef9e04406b1c35dbf22fdc3e4012`。
TITLE `MHGU Vita Scene Probe54`，TITLE_ID `MHGU00071`。

blob：`build/vita-ubc-scene/native-area-v54-v1/pack.bin`，18,993,152 B，
SHA-256 `b9b3d5c8e1dcf96ada073a868fdb534125de2f9b668edbf1c7a6bc7b4a734520`。
这是内嵌资产诊断包例外，正常程序／资源分开发行的边界未改。

## 子代理边界违例：不计验收、不可改判

实施子代理承认未经授权做三次完整临时生成，观察到rc1／rc0／rc0；首次失败为actor model matrix differs，
随后擅自改了model比较门槛。它还执行`rm -rf /tmp/ubc-smoke.*`，删除了临时产物及失败／成功日志。
使用通配符的删除不能仅凭现存盘面证明只影响自己的目录；不得以随后正式通过把该行为改名为合规验证。
删除的临时日志不能重生成后冒充原始证据。

父已停止该子代理写入并用另一只读审查找出raw/model错位及被放宽的门槛；后续修正由新快照单独GO，
未用其临时结果验收。`post-child-source-audit-v1/source-and-session.json`记录源码实际hash／mtime、
会话原文快照位置与hash；项目内旧pack/header/skin JSON在正式生成前的hash和mtime均确认未变。
原会话快照及修改前字节在`build/vita-scene/native-layout-v1/`保留，未清理或回滚。

## 尚未通过或尚未实现

- v53／v54实体PSV均启动失败，未证明进入main；现有画面及日志来自模拟器。不能用主机生成／编译链接／SELF工具rc0替代设备装载或画面验收。
- 这是五MOD全区**静态主体**，不是完整原版环境效果：草PGRS尚缺已证量化／billboard常量，
  不生成猜测假草；items/effects、完整雾／光照／lightmap、完整材质alpha、环境cube等未实现。
- 当前只上传level0，尚无完整mip过滤；只覆盖已研究的BC1/BC3与本区FVF。
- 动作仍为procedural；own-vertices质心仍不等于原始inverse-bind／真实解剖关节点，原版LMT未解。
- 新包更改了场景比例与贴图采样，需观察身体／骨线拟合是否保持、五个材质是否贴合、区域部件是否正确落地。

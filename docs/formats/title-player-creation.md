# 建角预览的 MOD、常量和 VPM2

## 开发机输入

`python3 -B tools/vita/pack_creation.py references/repacks/switch_pack/updated/romfs/nativeNX/arc/player/com creation.zip --boot MHGU-Vita-BootResources-v297.zip` 读取男女直属 ARC 和 060、663 下的装备。ZIP 从 `ux0:/data/mhxx/data` 解压，更新 `native/player/creation.vpm`，另增加 `native/cpu/kbd/<语言>/dictionary_rabbit0_<语言>.a`。转换工具检查 5 个 NJDC 词典的文件头。游戏初始化 InlineKeyboard 后会读取该资源。只读挂载把 `nativeNX/system/swkbd/iwnn` 映射到短目录 `kbd`，避免超出设备路径层数。

在匹配的 1.4.0 输入中共读取 112 个 MOD。建角完成后的选档预览请求 663 系列的头、身、臂、腰和腿。增量包将男女各五个 ARC 的索引、独立内容文件和选档所需的 1131 行成员记录一起生成。转换器还读取进村时请求的 `loc/arc/village/common.arc` 和 `eng/arc/village/common_eng.arc`，输出索引与离线解压的成员。最终覆盖 `native/cpu/catalog.mrsc`（5752 行，含 `loc/arc/quest/vq.arc` 的 3904 个成员）和 `native/cpu/player.mrsc`（1426 行）。`vq.arc` 的 488 个 0x1bbfd18e 成员分别对应原有的 369 字节 `.ext` 直读文件。两条路径分别打包。这些资源不覆盖完整村庄。VPM2 部件 5 和 6 分别对应 helm、wst。使用男女各自的皮肤、眼睛和 make 基础贴图，其他部分使用模型同名 BM。跳过无基础 UV 的桥接几何。贴花在普通几何之后绘制，透明边缘使用阈值裁剪。光照和发片透明度近似显示。

肤色编辑读取 `HD_demo_hadairo_NOMIP`。该 512×16 RGBA8 图像由 TTX 离线恢复为行距 2048 字节的 `native/player/skin.rgba`。程序核对当前绑定的 GXM 摘要和线性文件的 SHA-256 后，将整张表按调用方行距写入取色缓冲区。原版低层对象 +0x34 为采样槽，+0x3c 指向纹理对象。现场见本地 v314 的 palette-read 与 palette-ttx 记录。

## 猎人语音和装备声音

`arc/player/com/[mf]/vo` 下的 48 个 ARC 和 `arm` 下的 22 个 ARC 使用与装备相同的短路径映射。每个语音包有 15 个 0x79c47b59 音频成员，每个装备声音包有 2 个，起始四字节均为 02 00 00 00。每包另有各一个 SBKR（0x15d782fb）与 SRQR（0x1bcc4966）。这批成员按完整的 80 字节键去重后在 catalog.mrsc 增加 880 行，使用原有 kind 7 和离线解压内容文件。player.mrsc 不变。

## 顶点

MOD 0xd4 的原语表项长 48 字节。原始顶点起点为顶点段基址加 vertexBufferOffset 加 vertexStart 乘 stride。索引按小端 u16 三角带读取，遇 ffff 重启，减去 vertexStart 后生成三角形。xyz 是开头的三个 s16，除以 32767。法线取 +8 处的三个有符号字节。UV0 是半精度浮点数对。

| FVF | 步长 | UV0 字节偏移 | 关节和权重 |
| --- | --- | --- | --- |
| a8fab018、d877801b | 20、32 | 16 | +6 单个 u8 关节 |
| c31f201d | 24 | 16 | +20 两个半精度关节号，首权重为 +6 的 u16 除以 32767 |
| 14d40022 | 28 | 20 | +16 四个 u8 关节号，首权重同上，另两项为 +24 的半精度浮点数对，末项取余量 |
| bb424027 | 36 | 24 | f_hair021 使用 +16 起的 8 个 u8 关节号。+6 的权重除以 32767，+12 的 4 字节各除以 255，+28 的两个半精度权重后补余量。取最大的四项后重新归一化。 |

## 运行时关联

v299 建角现场的命令、常量和顶点前缀记录在本地 `build/native-title-v243/evidence/way-v299-{model,whichparts,palette,layout-ib}-v1/stdout.bin`。例如男 060 躯干原语 first 751、count 947，绑定步长 28，顶点流偏移 0xf28。命令 +0x0c 取得消费记录。记录 +0x10 指向相机常量，其前 16 个 float 是世界到裁剪空间矩阵。记录 +0x0c 指向首个常量，现场首字为 0x3b400000。骨骼矩阵观测到位于该地址加 0x100 或 0x300，每个关节三个 float4 行。仅在矩阵行长度与 MOD 中 0x84 + 88 × 关节数处的比例相符时接收。以上相邻地址关系只在本输入的建角路径观察，其他格式不能据此类推。

菜单 SPK 6303 在同一进程的 IA 开头为 22、0、20016（十六进制），其它三种已检查的纹理程序为 22、18025、20016。只有 6303 允许缺少顶点颜色，原常量槽位见 [菜单选中条](title-gui-menu-strips.md)。

脸型特写的躯干还观测到 +0x400 连续 57 行矩阵。每种候选位置仍须通过关节数、有限值与行长检查。消费记录 +0x24 指向材质常量，+4 起为 RGB。眼色使用记录 +0x14 指向的 UV 变换，其 +0x2c 与 +0x3c 是行末平移量。Type 1 到 Type 7 实测由 (0, 0) 变为 (0.5, 0.25)。见本地 v311 的 facezoom、eye-base 与 eye-next 记录。

## VPM2 和 GXM

64 字节小端头为 VPM2、行数、行长、数据段长度、32 字节行区 SHA-256 和 16 字节保留区。每行 108 字节，前 14 个 u32 依次为原始 first、count、步长、部件、关节数、数据段相对偏移、字节数、顶点数、新索引数、贴图相对原语开头的偏移、宽、高、格式、模型序号。格式低 8 位为 BC 编号，第 8 位表示贴花，第 9 位表示眼睛，第 10 位表示脸部 XfBA__ 图层。女性脸型 6 的 first 738、count 73 对应嘴周，单独读取的颜色是白色。该层改用当前脸部索引数最多的普通表面所提交的肤色，保留眼色和面部彩绘各自的常量。随后为 f32 比例、16 字节原顶点流前缀和 32 字节原语 SHA-256。

数据段每条原语依次存 64 字节顶点、u16 三角形索引和对齐至 64 字节的 GXM UBC1 或 UBC3 一级贴图。顶点为 16 个 float，顺序是位置 3、UV 2、法线 3、关节行号 4、权重 4。关节行号等于关节号乘 3。切换原语集合时重新装载，1 MiB 映射块由帧尾 GXM 完成等待保护。构建着色器用 `/usr/bin/python3 -B tools/vita/build_title_player_gxp.py <新输出目录> --header <新头文件>`。保留两个 .cg 文件和离线生成的 title_player_gxp.h。

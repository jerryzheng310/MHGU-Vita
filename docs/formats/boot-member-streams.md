# 启动成员与 MRSC v1 扩展

适用于 Switch 1.4.0 对应的启动资源。v264 的目录有 425 行，去重后有 414 个成员文件。程序与资源仍分开，设备资源根仍为 `ux0:/data/mhxx/data`。

## 从日志复核

`debug/aot.log` 里的六个 TEX 摘要是原始 ARC 表项 80 字节的 FNV-1a，依次为 `771219a2`、`d25d5519`、`3b421d87`、`cae8d064`、`a3b68e83`、`3d308565`。它们对应 `resident.arc` 的下标 0–5，每页解压后 5,594,176 字节。日志显示加载在推进，不能据此判断死锁。下标 14 的 `table\amuletSkillData00` 类型为 `000692f5`，旧版工厂钩子在 LR `0xd3a7c0` 遇到它会返回 0。日志没有记录运行到该下标。

## 离线文件与原版加载器

新种类 `kind=7` 表示交给原版 Load 的原始成员流。沿用 16 字节头及 128 字节行。每行由原始 80 字节键、解压结果的 32 字节 SHA-256 和小端 `<QII>` 的字节数、7、0 组成。声明尺寸取键偏移 72 的低 29 位，须等于实际字节数且在 1 字节至 16 MiB 之间。

转换器按原归档 SHA-256 选取已核对的输入，严格解压。原有种类优先，单级 TEX 走 TTX。对按键升序排列的所有 kind 7 完整行连续计算 SHA-256，结果须为 `de5ffe584b0550e53883077e3f88c79024595855abbf4cea8f999a0d8e48a5e4`。转换、打包与端上分别核对。没有为未知类型开放通用加载。

| nativeNX 下的归档 | 种类 1–6 | 新增 kind 7 | 仅单级 TTX |
| --- | ---: | ---: | ---: |
| sa/NX/root.arc | 1 | 0 | 0 |
| arc/ui/equipMsgData.arc | 17 | 0 | 0 |
| eng/arc/warning_eng.arc | 2 | 0 | 4 |
| eng/arc/title_eng.arc | 22 | 3 | 16 |
| eng/arc/resident_eng.arc | 95 | 14 | 10 |
| loc/arc/resident.arc | 5 | 188 | 4 |
| loc/arc/title.arc | 0 | 78 | 0 |

v263 在读取英文标题归档后打开 `nativeNX/arc/ui/equipMsgData.arc` 失败并退出。v264 对该归档沿用 root.arc 的离线索引方式。原件共 481324 字节，端上只保留 12 字节头和 17 条 80 字节原键，共 1372 字节。17 个成员全部为 GMD，按 kind 4 单独部署。构建时逐项核对原始键、解压长度和 SHA-256。

多级 TEX 包括 resident 下标 0–9 和 title_eng 下标 22、25、26。运行时读取 `native/cpu/members/<sha256>.cpu` 并校验完整内容，以非拥有模式挂到原版 `MtMemoryStream`。原版工厂保留真实返回值，原版纹理加载器自行选级。v267 为十张字体页和三张 HD_dl 分别生成完整 TTX v2 链。47 个文件中，34 个为单级，13 个为多级。原版读取的 MRSC 字节不变。原工厂返回后，以 rTexture 的 +0xd0 取得 low，校验对象类型、宽高、格式与级数后才关联。实测字体 low 的 +0x34 为纹理槽号，+0x3c 为 NVNtexture 指针，1024 方形页的 low 有 10 级而原件和 TTX 有 11 级。关联时只记录元数据，实际采样时才加载 GXM 纹理。SBKR、SRQR、STQR 沿用该流。日志中缺失的 `native/cpu/nativeNX/sound/wave_vib_comNX.vibpl` 单独按 VBPL、131100 字节和 SHA-256 校验。

## ADPCM 的流类型

`0x79c47b59` 仍为 kind 7。逐项核对了 resident 的 44 条单声道和 title 的 67 条单声道、3 条双声道。成员以小端 v2 头开始，偏移 4 的 u16 为声道数，偏移 8 的 u32 为每声道编码字节数。总长等于 24 加声道数乘以（96 加每声道编码字节数向上对齐至 256）。

v259 的 Vita3K 调试记录显示，resident 下标 70 的声音库正在处理首个音源，音源的 `+0x68` 为零。原版 `0xd6ad4c` 按流类型选择分支，`MtMemoryStream` 分支会保留数据指针并跳过普通 v2 头解析。桥接层释放临时数据后，该指针失效。后续 `0xd6b8d8` 循环按声道数乘以 256 推进，零声道导致停滞。

v260 保留调用方的原版归档条目流及 Size，复用 SPK 已有的作用域内 Read 接管。先按完整键、头、长度和 SHA-256 校验离线成员，再向原版加载器提供成员字节，由它自己解析头和持有音源数据。

## v261 英文常驻资源

v260 在 Vita3K 中读完常驻音效后尝试打开 `eng/arc/resident_eng.arc`，随后打开独立的 `eng/GUI/02_common/font/font_festa.gfd` 失败并退出，结果为 `2002-4000`。v261 把英文常驻包的 47 个 GUI、48 个 GMD 和 14 个其他成员加入 MRSC，另转换 9 张 BC3 和 1 张 RGBA8 单级纹理。原版加载器仍使用归档条目键。三个独立字体文件按路径、魔数、大小和 SHA-256 校验，路径大小写保持不变。

v261 的 Vita3K 日志显示，英文常驻包第 3 号 GUI 还会单独打开 `eng/GUI/99_texture/HD_load04_BM_NOMIP.tex`。其余三张 HD_load 纹理在包内。另有 `title_eng.arc` 下标 29 引用 `ger/GUI/02_common/font/font_festa`，对应的 GFD 与英文字体同哈希，路径不同。v262 的打包器校验并保留这两条独立路径，MRSC 与 TTX 无变化。

## v263 的目录深度

本机 Vita3K 的 `check_path_names` 最多接受 10 段路径，含文件名。v262 的英文字体已存在，打开与查询均返回 `0x80010016`。资源根 `ux0:/data/mhxx/data` 用掉 3 段，ZIP 内最多再用 7 段。打包时先核对原始文件身份，再按下表合并目录。端上只在只读资源挂载点匹配完整目录边界，存档和 SD 卡路径沿用原规则。

| 游戏请求的目录 | ZIP 内的目录 |
| --- | --- |
| `nativeNX/eng/GUI/02_common/font` | `native/cpu/nativeNX/eng/GUI/02_common_font` |
| `nativeNX/ger/GUI/02_common/font` | `native/cpu/nativeNX/ger/GUI/02_common_font` |
| `nativeNX/sound/bgm/title/wav` | `native/cpu/nativeNX/sound/bgm/title_wav` |

## 重建

沿用已有的 AOT 生成清单和 movie00 媒体。以下为三条命令的参数示例，正式执行时分别通过 `tools/mhxx/evidence_run.py`，使用新的输出路径。

```sh
python3 -B -m tools.mhxx.native_cpu_resources --boot-streams \
  --input-root "$PWD/references/repacks/switch_pack/updated/romfs" \
  --archive nativeNX/sa/NX/root.arc --archive nativeNX/eng/arc/warning_eng.arc \
  --archive nativeNX/eng/arc/title_eng.arc --archive nativeNX/loc/arc/resident.arc \
  --archive nativeNX/eng/arc/resident_eng.arc \
  --archive nativeNX/arc/ui/equipMsgData.arc \
  --archive nativeNX/loc/arc/title.arc --out build/native-title-v243/boot-streams-new

python3 -B tools/mhxx/stage_title_textures.py --full-mips \
  --romfs references/repacks/switch_pack/updated/romfs \
  --out build/native-title-v243/title-textures-new

python3 -B tools/mhxx/pack_v243_boot_resources.py \
  --game references/repacks/switch_pack/updated \
  --generation build/native-title-v243/generated/manifest.json \
  --cpu build/native-title-v243/boot-streams-new \
  --media build/native-title-v243/movie00-media-v2 \
  --title-textures build/native-title-v243/title-textures-new \
  --out build/native-title-v243/boot-resources-new.zip
```

旧版 `build/native-title-v243/evidence/boot-load-resource-inspect-v1/stdout.bin` 记录 299 行、290 个成员文件，原 30 行逐字节保留。资源覆盖检查不能证明设备已加载、出画或播放声音。

## 已有系统存档后的影片请求（v270）

Vita3K 的 reload-v269-vita3k-v1 在读取 system 后实际打开 nativeNX/movie/movie06.mp4，
缺文件时以 2002-4000 退出。该次运行未到解码阶段。不要仅按静态编号表推断开场只用 movie00。
程序的 IFile 接口需要可读的容器，媒体接口另用资源名查 MVMC。两个接口共用同一个逻辑文件名。
以下命令保留原有 movie00 的单片媒体目录，另建 INTRO。每条命令经 evidence_run.py 分别记录，
两次封装分别将 NN 设为 00 和 06，使用 /usr/bin/ffmpeg n9.1。只重封装视频与音频，保留编码。

    mkdir -p "$INTRO/nativeNX/movie"
    /usr/bin/ffmpeg -nostdin -n -hide_banner -loglevel warning -i "references/repacks/switch_pack/updated/romfs/nativeNX/movie/movie$NN.mp4" -map 0:v:0 -map 0:a:0 -c copy -map_metadata -1 -movflags +faststart "$INTRO/nativeNX/movie/movie$NN.mp4"
    python3 -B tools/mhxx/vita_movie.py --input "$INTRO/nativeNX/movie/movie06.mp4" --out "$INTRO/bake"
    python3 -B tools/mhxx/vita_movie_store_set.py --clip "$INTRO/bake" --resource-key nativeNX/movie/movie06.mp4 --out "$INTRO/stores"
    python3 -B tools/mhxx/vita_media_catalog.py --stores "$INTRO/stores" --out "$INTRO/media"

给上面的打包命令加 --intro "$INTRO"。打包器按电影名升序合并两条已核对的 160 字节记录，
写出 16 字节 MVMC v1 头与记录。每个片段校验原生索引、视频和音频拼接摘要，以及重封装文件摘要。
只有这两条固定的 native/cpu/nativeNX/movie/ 路径可携带重封装 MP4，原版 MP4 不直接入包。

## 影片后角色资源（v275）

v273 中确认跳过 movie06 后，IFileSystem 访问 nativeNX/arc/player/com/m/m_hair000.arc，
原端上路径超过十级，资源包中也没有这个文件。只读资源挂载将 nativeNX/arc/player/com
前缀缩短为 player。打包器选项 --title-player 处理原路径下 m、f 的直属 ARC 和各自
001 目录的 ARC，合计 106 个。按相对路径升序连接每个 ASCII 相对路径、零字节及原文件
SHA-256 的 32 字节原值，整体摘要为 13bd23a20d6e6e3598c8e87dc224f0a3d33539955084d8a3ae999ce8c54d147a。

每个端上 ARC 仅含 12 字节头和原 80 字节键。解压校验 TEX、MRL、MOD、CTC、CCL、XFS
的类型散列、四字节文件头和实际长度，按上文 kind 7 生成 529 条独立键，放在
native/cpu/player.mrsc。完整行按键升序串联的摘要为 39911ccc5cdb5bfac6b33b35b2cd9172e306a417041d094f20575bcedf2a56d7。
端上根据键名 player\mod\ 选择该表并校验全部行，内容仍经 members 目录交给原版加载器。
这条路径只提供原始 CPU 数据，未验证角色模型的 GXM 渲染。

## v277 角色公共与大厅索引

保留 v275 的 106 个选择，再按顺序追加 com/com.arc、lobby/com.arc 和 lobby/make.arc。
本版以 nativeNX/arc/player 为相对路径起点，按前述拼接法得到输入摘要
aa0d18ce92c1ef82c505c4a921f2882aa75ce47978ee29a6e8358ddfd8c93e38。
com 目录仍映射到 native/cpu/player，lobby 保持 native/cpu/nativeNX/arc/player/lobby。
三张新增索引分别有 227、291 和 2 条记录。原版工厂走 LMT 的 7 条使用 kind 1，
其余为 kind 7。player.mrsc 全部 1049 行按键排序，合并摘要为
79fcb33383379b9bb01499441c3accad20ab3786b8b903479af8437a3a5e77b2。
按类型和路径选择角色或启动表，再校验完整键、行集和成员摘要。共用路径不覆盖原表。
本次只提供给原版加载器的 CPU 数据，模型和动作的实际显示仍待验证。

## v278 标题加载资源

在 v277 的 109 个索引后加入 weapon/w01/134.arc，输入摘要改用 nativeNX/arc 下的相对路径，
得到 9bb9026e59d01726422d82c70198c4f95e2c4797301e8d5e9a6dd2c6621fce1d。
新增索引保留在 native/cpu/nativeNX/arc/weapon/w01/134.arc。5 个 TEX、2 个 MRL、
2 个 MOD 使用 kind 7，player.mrsc 的 1058 行摘要为
c3dbbbe6ecce428c43a74db198df4fd6519f81832c2b5cd125c7f342c04703a3。
w01 下的 pwl 仍归启动表。这里只提供加载器读取的成员，不代表已实现模型绘制。

## v293 标题角色资源

在 v278 的男女装备 001 同级收集双方 060 目录内实际存在的 arm、body、leg 索引，
仍与脸和发型索引一起按路径排序。在 weapon/w01/134.arc 之后追加 weapon/w01/g00.arc，
其中两条 LMT 使用 kind 1。男女 060 下均无 helm.arc 和 wst.arc，不合成替代文件。
共 117 个 ARC，按 v278 的相对路径规则得到输入摘要
1fa59bc3b3fb25fac78b0baa7bc3edab25175a2cd4b3737985adb69fba59f71e。
player.mrsc 共 1081 行，行区 SHA-256 为
fe8609414915ad25161e814a04ade60fa2b78ce37b6618f1862ddcdc2511fd56。
程序按此摘要验证，须搭配 v293 资源。该索引只描述加载流，不证明角色模型已渲染。

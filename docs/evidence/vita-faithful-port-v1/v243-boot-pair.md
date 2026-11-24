# v243 VPK 与配套启动资源

这是一套可部署的**启动构建**，不是已验证可玩的游戏。VPK 直接启动原版 AOT，不使用旧替代菜单或独立播放器。此轮未在 PSV 运行。

| 产物（`build/native-title-v243/vpk-v1/`） | 字节 | SHA-256 |
| --- | ---: | --- |
| `MHGU-Vita-AOT-v243.vpk` | 75,671,847 | `c97cf8f09c0f5af1149e231410a91671a91e6091308bb0d78c6ce8babf3c7a57` |
| `MHGU-Vita-BootResources-v243.zip` | 376,274,591 | `1c63af929b6f9765c90956453b0c014f0c3628ed319478f7f4361621c159f2fe` |

安装 VPK（Title ID `MHGU00071`，与同 ID 的旧版互相覆盖），把 ZIP **内容**解压到 `ux0:/data/mhxx/data/`。核对 `ux0:/data/mhxx/data/main`、`native/cpu/catalog.mrsc`、`native/media/catalog.bin` 三者的相对位置；不要多套一层 ZIP 同名目录。不要用旧 v6 包替换此树；如果已有其他版本的资源，先备份，避免混用。无需 `boot_guest.flag`。

ZIP 有 36 个成员：`main`、`sdk`、`main.npdm`，两个直读文件（`serial.srt`、`AppShaderPackage.mfx`），已激活的 `root.arc` 索引及其 CPU store（25 条记录引用 24 个唯一 payload），`movie00` 的媒体目录和一份 `NOT_READY` 清单。厂牌和标题 ARC 仍缺 TEX 原生绑定、保持 inactive；影片数据已就绪，不代表原版 GXM 呈现或菜单音效接通。无原版 RomFS 镜像、旧菜单包或游戏程序嵌在资源之外的 VPK 载荷。上面两行与下面的旧命令是**扩展前**的 v243 成对记录，原样保留作历史；扩展后的标题资源准备层包见[扩展后重装配](#扩展后重装配标题资源准备层)。

## 重新装配 ZIP

使用同一原件、生成清单、CPU stage 与 [movie00 媒体目录](../../native-media.md#从原片重建单片-movie00)。在仓库根运行，`evidence` 和输出名称必须是新的：

```sh
R=build/native-title-v243
python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/resource-pair-package-new" -- \
  python3 -B tools/mhxx/pack_v243_boot_resources.py \
  --game references/repacks/switch_pack/updated --generation "$R/generated/manifest.json" \
  --cpu "$R/native-cpu" --media "$R/movie00-media-v2" \
  --out "$R/vpk-v1/MHGU-Vita-BootResources-v243-new.zip"
```

本次正式记录在 `$R/evidence/`：`production-vpk-zip-crc` 验证 VPK CRC，`resource-pair-vpk-identity` 独立核对 SFO 和 SELF；`resource-pair-package` 和 `resource-pair-inspect` 核对 ZIP CRC、成员表、35 个载荷 SHA-256 和安装根。均不代表实机验收。

## 扩展后重装配：标题资源准备层

同一个打包器 `tools/mhxx/pack_v243_boot_resources.py` 扩展了四点，不新建第二个打包器：MRSC 收 `kind 5 GFD`（`0x2d462600`）与 `kind 6 GII`（`0x07f768af`），上限各 1 MiB，与 [`native_cpu_resources.py`](../../../tools/mhxx/native_cpu_resources.py) 的 profile 一致；`nativeNX/eng/arc/warning_eng.arc` 与 `title_eng.arc` 按原样字节进直读白名单（落在 `native/cpu/…`，即端上 `ux0:/data/mhxx/data/native/cpu` 资产根，原加载器按 `<前缀>\<名>.<扩展>` 拼路径读它们），头按实际 ARC 容器校验（`ARC\0`/`ARCS`/`ARCC`＋版本 `0x11`＋条目表长度）；新增可选 `--title-textures`，把 [`stage_title_textures.py`](../../../tools/mhxx/stage_title_textures.py) 的成品按 `native/title/<sha256(key)>.ttx` 收录（设备根 `TITLE_TEXTURE_ROOT=ux0:/data/mhxx/data/native/title`）；`boot-resource.json` 仍 `NOT_READY`/`playable: false`，并新增 `contains`／`stillMissing`／`nativeTitle.textureStore` 如实列明收录与缺口。

TTX 校验合同见 [标题 TEX 直读](../../formats/title-texture-store.md)：文件名必须等于内嵌 80 字节 key 的 SHA-256，144 字节头的宽高／格式／`level0Bytes`／`source_mips`／`payloadBytes`／SHA 自洽，文件总长 `==144+payloadBytes`，载荷 SHA 重读一致，key 的 type 字段须为 `TEX`；覆盖性从 `--game` 的两个标题 ARC 重算唯一 TEX key census（与 stager 同口径：23 唯一、20 单级＋3 多级），目录键集与 census 必须精确相等，缺件或多件都 refuse。`v1` 只收 `source_mips == 1`，`v2` 只收完整方形 RGBA8 链。**CPU manifest 的 inactive 标志不动**：两个标题 ARC 仍 `ARC_NOTREADY`／`active: false`，只有 92 字节 `root.arc` 索引是 active。

```sh
R=build/native-title-v243
python3 -B tools/mhxx/evidence_run.py --out "$R/evidence/pack-extension-title-v1" -- \
  python3 -B tools/mhxx/pack_v243_boot_resources.py \
  --game references/repacks/switch_pack/updated --generation "$R/generated/manifest.json" \
  --cpu "$R/native-cpu-font-v2" --media "$R/movie00-media-v2" \
  --title-textures "$R/title-textures-native-full-v2" \
  --out "$R/pack-extension-v1/MHGU-Vita-BootResources-v243-title-v1.zip"
```

实际输出（`exit 0`）：

```text
pack_v243_boot_resources: wrote .../MHGU-Vita-BootResources-v243-title-v1.zip: 66 members, 420322291 payload bytes, 420337272 ZIP bytes, sha256 c3c98b9d511aa8afceb8168efd60f0c3d2328bcf603202c2a1f04c8b0ec5b2ae, CPU rows 30, CPU unique members 29, media nativeNX/movie/movie00.mp4, title ARC originals 2, title textures 23, status NOT_READY
```

独立复核该 ZIP：66 个成员全 `STORED`、CRC 干净；`native/title/` 恰 23 件且键集与 store 相同（20 件 v1＋3 件 v2，共 37,817,580 字节）；两个标题 ARC 原件与 romfs 原件逐字节一致（`warning_eng.arc` 556,070 B `e9d3f626db88c10e8448ea80f818e18b24ea1d7b055fa16ee93bb9e70ef35950`，`title_eng.arc` 5,216,607 B `237abfc5379646d54e867bfafebf947fef5a886f51886c9ed4da0d04444342a4`）；font store 29 个成员逐字节一致；`boot-resource.json` 仍 `NOT_READY`。用旧 `--cpu native-cpu` 时打包器仍是 38 个成员（比旧记录多两枚标题 ARC 原件），说明 kind 扩展没有改动旧输入路径。

拒绝路径真实触发过（`/tmp` scratch，`exit 90`，各一行原因，未生成 ZIP）：TTX 缺件 `title texture store does not match the title ARC TEX census: missing=[...]`；多件 `... extra=[...]`；破坏载荷 `... payload SHA-256 ... != the header ...`；`kind` 越界 `CPU catalog row 1 has unsupported kind 7`；把多级文件的版本改成 1 → `is TTX v1 with 11 source mips; only single-level sources are accepted as v1`。

证据目录 `$R/evidence/pack-extension-title-v1`（正例，`exit 0`）与 `$R/evidence/pack-extension-before-v1`（扩展前打包器字节快照，SHA-256 `91388c3ba15348cc25576e3318fef038342e1d8049bfb3fdd401c738a0f55c7d`）；反例在 `/tmp` scratch，不入库。仍**没有**设备运行证据：标题 ARC 未激活、音频 0 件、字体页运行期内容未闭合，TTX 落盘不等于纹理已装载或出画。

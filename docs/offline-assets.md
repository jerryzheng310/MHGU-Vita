# 离线资源转换（原版 romfs → Vita 直接文件）

> 本页保留早期转换工具的范围。v320 运行资源请按[游戏资产提取](game-assets.md)生成 v297 基础包和 v319 覆盖包。

原版 romfs 只作开发机离线脚本输入。`tools/mhxx/vita_assets.py`（515 行，SHA-256 `33f2cfe9…`）
读取**已解包目录**，生成端上直接读取的转换文件；不读取 NCA／`ROMFS.bin` 镜像，不挂载 RomFS，
不写 `--romfs`。PSV 不读取、不挂载、也不构造虚拟 RomFS 镜像；端上只直接读转换后的文件。

## 命令

```sh
# 默认 --scope all：全部 ARC 成员与松散文件
python3 -B tools/mhxx/vita_assets.py build \
  --romfs references/repacks/switch_pack/updated/romfs \
  --out build/vita-offline-assets-v1/<new>

# 纹理子集：一个 ARC，可重复 --arc；默认不带松散文件
python3 -B tools/mhxx/vita_assets.py build \
  --romfs references/repacks/switch_pack/updated/romfs \
  --out build/vita-offline-assets-v1/<new> \
  --scope textures --arc nativeNX/arc/stage/m24d/a01.arc --zip
```

- `--out` 必须不存在（空目录也拒绝）；输入与输出不能互为祖先；输入树中的符号链接拒绝。
- 每个 ARC 成员沿用 `Arc.member_data` 的 256 MiB 上限、表／压缩区间／精确长度检查；没有猜测解压。
- 失败不自动重试、不清理、不复用已有输出；原版输入只读。

## 输出

- `extracted/<sha256>.bin`：原版解包字节，按内容寻址；只是开发机中间物，**不进 ZIP**。
- `native/textures/<identity>.<bc1|bc3>`：此纹理工具支持的 native 输出——GXM swizzled level 0 BC1／BC3
  payload。identity 是对最终字节＋format＋尺寸＋mip／layout＋flags 的完整 SHA-256；写入前后回读长度与 SHA。
- `manifest.jsonl`：每个 identity 一行（源 ARC／成员、类型、源 SHA、extracted 引用、状态、原因、native 路径与元数据）。
- `summary.json`：converted／failed／unsupported／out_of_scope、选择、源统计、native 字节、
  `scopeComplete`、`gameComplete`（恒 false）与未实现的 HLE／runtime seam。
- `errors.txt`：失败行与致命／ZIP 错误。
- `native-assets.zip`：仅在 `--zip` 且 `scopeComplete` 时生成；ZIP_STORED，只有 native payload＋裁剪的
  `runtime/package.json`／`runtime/textures.jsonl`；带 `testzip`、条目数与逐 payload SHA 回读；不是 VPK。

## 当前支持

只支持 TEX 格式 `0x13` BC1、`0x17` BC3，header word1 `0x200080a0`，level 0，POT 尺寸。
`nativeize_textures()` 保留 bit-3 GXM swizzled flag 与 swizzle 往返检查。payload 不是 GXT／TEX 容器；
runtime native loader 仍 pending，必须由 Vita loader 读 metadata＋payload 并调
`sceGxmTextureInitSwizzled`。

`--scope textures` 把非 TEX 标 `out_of_scope`；不支持的 TEX 仍阻塞完成。`--scope all` 把未知／非 TEX
标 `unsupported`，因此完整游戏目录不会完成。`scopeComplete` 要求至少一个真实 native 文件、零 failed、
零 unsupported；`gameComplete` 恒 false。**此工具不转换电影**；另有[电影离线管线](native-media.md)，已完成 10 段的原生流／索引准备，但未接端上播放。BGM、GUI、LMT 和完整 game loader 未完成。

## 实跑记录

- `native-m24d-build-v1`：rc2；父命令漏了 `--arc` 的 `arc/` 路径，诊断见
  [路径诊断](evidence/vita-offline-assets-v1/native-m24d-path-diagnosis.md)；失败输出不复用。
- `native-m24d-build-v2`：rc0；68 identities、43 converted、25 out_of_scope、0 failed／unsupported；
  native 16,103,936 B；ZIP 16,148,981 B／45 entries。
- `native-m24d-inspect-v1`：独立全 SHA／CRC 通过；v64 场景用到的 41 张地图 payload 逐字相同，
  另 2 张新增未被旧场景使用（不扩大实机验收）。
- 这些只对应 `nativeNX/arc/stage/m24d/a01.arc` 的纹理子集，不写成完整游戏资源或 `gameComplete`；
  archive132 中断且无结果；后续独立构建 v136 已完成 416 对象归档／双模式链接，不是功能验收。

## 全输入清点与直接文件接口

`tools/mhxx/vita_asset_inventory.py` 实跑：14,511 ARC／258,272 members，21,020 loose files；
35,531 files、266 type hashes，其中 238 类未识别。只做表／有界前缀清点，不等于完整解压 CRC 检验或格式转换。
记录在 `build/vita-first-native-release-v1/full-inventory-v1/`。

生产文件适配保留 `nn::fs::MountRom` ABI，转调真实 SDK `MountHost` 与 mount/accessor 表；
fsp cmd17 使用真实只读 HostFs，根为 `ux0:/data/mhxx/data/native/cpu`，必须是已存在的目录。
缓存只记录直接路径，不是 RomFS image；IStorage 200／202／203 仍拒绝。
416 对象归档与生产／诊断链接通过，不代表原资源入口已接通：原 ARC 解压流不能直接装入 native payload，
ARC member identity／factory／native TEX GPU 消费仍需安全接缝，不能照搬原 ARC 当作转换完成。

## 待办

补齐其它类型 converter／真实 ARC-entry 与 TEX native seam → 接真实媒体解码、声音、GXM 呈现与原版菜单。
Switch 调用协议保留；不恢复 fsp storage，不把 native BC bytes 当 TEX／ARC 返回 guest。
完整游戏资源 ZIP 与可用首版 VPK 尚未就绪，见[当前证据](evidence/vita-first-native-release-v1/README.md)。

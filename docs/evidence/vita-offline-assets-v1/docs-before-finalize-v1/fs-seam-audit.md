## Result
只读结论：现有唯一可复用接缝是 `HLE_FUNC` 对 main 的 nn::fs 导入做替换（`loader.c:398-400`），不是 fsp-srv/IStorage；本地与 baseline 均无 nn::fs `MountRom/OpenFile/ReadFile/GetSize/Directory` HLE。可在 nnSDK API 层拦截，但须整族替换并用 token 表返回 guest 句柄，FileHandle 宽度、mount 语义、实际调用面未证，暂不能安全实施。离线转换格式只有 native 的 `etc1_store` manifest 可读索引，guest 资产回调不存在，需先定位。

## Evidence
**1) 已有 HLE / baseline 实现？没有。**
- 本地 `src/aot/hle/` 无任何 nn::fs 符号；`MountRom` 在 `src/`、`tools/aot`、baseline runtime 仅命中 `references/MHGURecomp/runtime/forge.c:876-883`，那里用 `gsym/gcall` **调用 guest** 的 `_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci`，不是 HLE。
- baseline 只有 fsp-srv IStorage：`references/MHGURecomp/runtime/services/fs.c:22-38` `storage()` 内 `romfs_read(BUFP(b), off, size)`、`case 4: ... romfs_size()`；`:461,466` `case 200/203: ipc_return_object(resp, open_romfs_storage())`。
- 本地当前已删：`src/aot/runtime/fs.c:1-3` `// ... RomFS layer is deleted in this build (diagnostic v15)`；`:1815-1822` 200/203 → `FS_IO_ERROR`；`:1824-1832` 202 同。剩余可复用的是 save/SD 的 fsp-srv `IFileSystem/IFile/IDirectory` over sceIo：`:932` IFile Read、`:1026` GetSize、`:1439` OpenFile、`:1508` OpenDirectory、`:1748` `SERVICE("fsp-srv", ...)`。
→ 结论：只有 fsp-srv IStorage（禁止恢复）+ 本地 save/SD IFileSystem；**无 nn::fs 级 HLE**。

**2) nnSDK API 拦截可行性。**
- 可，接缝是 `HLE_FUNC`：`src/aot/runtime/loader.c:398-400` `HostFn impl = hle_lookup_impl(name); if (impl != NULL) { result = hle_register(name, impl); // a host implementation wins over the guest SDK's`。main 的 nn::fs 符号是 undefined import（`docs/evidence/.../aot-boot-plt-symbol-index-v1/main-jump-slots.jsonl:158` `shndx:0`），新 `src/aot/hle/fs.c` 写 `HLE_FUNC("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", ...)` 即拦截，调用方寄存器/栈 ABI 不变；无需改 `hle_symbols.txt`（那是 `HLE_SDK` 全量替换 SDK 内部调用的路径，`tools/aot/gen.py:525-530` 只对 defined sdk symbol 建表）。
- 但不是一个函数：OpenFile 产出 FileHandle，ReadFile/GetFileSize/CloseFile 按值消费（metadata：ReadFile `0x2455858` size 56、OpenFile `0x2456b5c` size 468、GetFileSize `0x2455c1c` size 144、MountRom `0x246dae0` size 376，`main-jump-slots.jsonl:148-149,158,381`）。必须整族替换或按 token 分流；`Unmount/OpenFile/WriteFile` 与 save 共用，需按 path prefix 分流并 forward 给 guest SDK（`forge.c:888-895` `c->pc = gsym(sym); rt_dispatch(c)` 是现有模式），否则 save 断。
- 不能直接返 SceUID：guest FileHandle 是 guest 内存的 opaque 值（`forge.c:876-883` 分配 16B、`OpenFile(&h,...)`、`LD32(h)`）；kernel `KObject` 无 file 类型（`src/aot/include/kernel.h:25`）。需新建固定 token 表（index+generation → HostFile/sceIo fd；SceUID 0 合法），Close 删表。
- 未证：FileHandle 是 4 还是 8 字节、按值寄存器、MountRom 的 mount 名/cache 语义、main 是否真调用 MountRom/OpenDirectory（import 列表≠调用证据）。→ **架构上可，当前不能安全实施**。

**3) guest 资产 loader 与离线转换格式。**
- 本地 AOT 无 guest 资产 loader/callback（`src/aot/hle/*` 无 ARC/MOD/TEX；`runtime/loader.c` 只 NSO/REL）。
- 唯一可读索引在 native 层：`src/platform/vita/etc1_store.c:109-145` `row_parse` 读 `"sha256"/"member"/"side"/"tier"/"color_bytes"/"alpha_bytes"`；`:150-165` blob 路径 `%s/blobs/%.2s/%s%s.etc1`；`:294-322` `etc1_store_load`。头 `etc1_store.h:1-11` 明确它只是 offline `tools/mhxx/etc1_convert.py` 的 device half，交给 GXM display path。
- manifest 行带 `arc/member/sha256`（`tools/mhxx/etc1_convert.py:181`），key 是原 member bytes 的 sha256；但只有 `scan`（前 N 行）+`load`，无 sha→row 反查，无 guest 关联。NVN texture record 只有 target/format/levels/pool/offset/address（`src/aot/hle/nvn.c:128-135`），无 name/path/hash。
- 所以：**不要用 `.etc1` 冒充 ARC/TEX**。可行接法是 guest 文件 API 仍给原容器 bytes（开发机解包到 `ux0:/data/mhxx/data/romfs`），转换格式仅在 scene extraction/native GXM 侧按原 member sha 查 manifest。若要求 guest loader 直接读转换格式，**该回调/接缝不存在，未知**，不能猜类布局。

**4) 推荐。**
明确：**需先定位接缝，不能安全实施**。唯一先做的只读定位（≤5 文件/区间）：用 `main-jump-slots.jsonl:148-158,380-381`；读生成 SDK 的 MountRom `build/mhgu-gen/switch-1.4-v11/sdk/sdk_004.c:5386`（376B，已见它检查 mount/cache 后调 `f_246e01c`）、OpenFile `sdk_003.c:6866`、ReadFile `:5554`、GetFileSize `:5816`，再读 main 实际调用 MountRom 的调用点，证 (a) mount 名字符串/是否调用，(b) FileHandle 宽度与按值 ABI，(c) 与 save 共用函数面。通过后才写 3 文件：新 `src/aot/hle/fs.c`（HLE_FUNC 族 + token 表 + 路径映射）、`src/aot/runtime/fs.c`（把 `boot.c:224` 已传入、`:1617-1625` 目前忽略的 `romfs_base` 存为只读根，不解析 RomFS）、`tools/vita/gen_game.py:164-170,198-203`（加入源列表）。不恢复 IStorage/伪 fs 服务/CPU 解码/编原菜单；NVN 仍只 scene extraction+自写 GXM，不翻译 shader。

注：`src/aot/runtime/fs.c` 在本次只读期间由 1911 行变为 1850 行（`storage()` 删除、头注释改为 diagnostic v15），以上行号取后一快照；未编辑/构建/测试/Git/网络。
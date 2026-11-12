## Review

### 已确定（原文/行）
- **基线一致**：`build/mhgu-gen/switch-1.4-v10/manifest.json` main/sdk NSO sha256=`b3935415…7645ef`/`9a9b7035…ac8b0`；v11 manifest 同输入 sha256、同 build id，v10 可直接用。
- **符号槽**：`main-jump-slots.jsonl:148-149,158,380-381`：main 0x1a38258/5c/80、0x1a385f8/fc → sdk 0x2455c1c/0x2455858/0x2456b5c/0x246d540/0x246dae0。
- **真实 MountRom 调用**：`main_306.c:2799-2805` f_15f0f28 常量 `0x15f0f30+0x400000+0x47000+0x6cc=0x1a385fc`；`main_210.c:8359` QueryMountRomCacheSize、`:8373` MountRom，`:8433/8447` 第二处。序列为 `r0=0x177AAE0`（mount name）、`r1=Query size 后分配器返回指针`、`r2=[sp+4]=Query 的 u32 size`；分配对齐 0x10。
- **真实 OpenFile/ReadFile**：`main_306.c:1238` f_15f04b4 常量 `0x15f04bc+0x400000+0x47000+0xdc4=0x1a38280`；`main_132.c:12359` 调用 `r0=&handle([r4+4])`、`r1=path`、`r2=mode`。f_15f0448=`0x1a3825c`；`main_132.c:11225` 调用 `r0=&out_count`、`r1=[r4+4]` handle、`r2:r3=offset64`、`[sp]=buf`、`[sp+4]=size`。

### ABI（确定）
- **FileHandle=4B**：OpenFile 成功路径只向 `*outHandle` 写一个 `ST32`（`sdk_003.c:6979-6983`）；GetFileSize 把 r1 直接当 `FileAccessor*` 传给 GetSize（wrapper `sdk_003.c:5816-5825`；`FileAccessor::GetSize` `sdk_003.c:3258`；`FileStorage::GetSize` 写 `out/out+4`，`sdk_003.c:327-343`）。
- `OpenFile(FileHandle*, const char*, int)`：r0/r1/r2，Result 在 r0。
- `ReadFile(u32*, FileHandle, s64, void*, u32)`：r0=out count，r1=handle，r2:r3=offset，`[sp]=buf`，`[sp+4]=size`；返回 Result r0。bytecount 只经 r0 指针写 u32，不是 r1 返回；wrapper `sdk_003.c:5554-5568` 原样保留 r0-r3，只把 ReadOption 放 `[sp+8]`。
- `GetFileSize(s64*, FileHandle)`：r0=out，r1=handle，Result r0；out 8B。
- `QueryMountRomCacheSize(u32*)`：r0=out，Result r0，写 u32（`sdk_004.c:4996`）。
- `MountRom(const char*, void*, u32)`：r0/r1/r2，Result r0；cacheBuffer 为 guest-owned，cacheSize 为 u32；SDK 把它作为 `f_246e01c` 的 stack 参数（`sdk_004.c:5412/5425`），HLE 不应释放或写。
- **save/rom 不按函数区分**：OpenFile 先 `FindFileSystem(&accessor,path)`（slot 0x2c52cfc，`sdk_003.c:6876`），再 `FileSystemAccessor::OpenFile`（slot 0x2c52d24，`:6915/6943`）。两者共用同一 OpenFile/ReadFile/GetFileSize；路径 mount 前缀是唯一分流点，MountSaveData/MountRom 只决定 mount 表项。

### 接缝与现状
- **可复用 HLE_FUNC**：`loader.c:398-400` HLE 优先于 guest SDK；`hle.h:11-42`；`dispatch.c:36 hle_lookup_impl`。
- **可复用 original lookup**：`loader.c:333 loader_find_symbol`（只找 shndx!=0 的定义，能拿到 sdk 0x2456b5c）；`dispatch.c:76 guest_sym`、`:232 guest_call`、`:179 fnhook_call_original`、`:135 fnhook_set`。baseline `forge.c:68/82` 的 gsym/gcall 未编入本 port，不能当本地实现；本地 `guest_sym` 缺失即 FATAL，软查找用 `loader_find_symbol`。
- **当前无 nn::fs HLE**：`src/aot/hle/` 无 nn2fs；`hle_symbols.txt` 无 fs；`fs.c:1-3` 删 RomFS，`:1619-1629` 忽略 romfs_base，`:1815-1829` 拒绝 fsp 200/202/203，`:1439` OpenFile 仅 save/SD。故现在 MountRom 会走 SDK→fsp-srv 并失败。
- **资产回调 unknown**：main 的直接文件访问只见 `f_a2b1ec` 这一 generic path-open/read 包装（`main_132.c:12359/11225`），无 format/member 参数；未找到 ARC/TEX loader 入口、回调或地址。NVN `NvnTexture` 只有 target/format/dim/pool/offset/address（`nvn.c:128-135`），无 path/hash/member。etc1 manifest 以 `arc/member/原始 sha256` 为键（`etc1_convert.py:181/253`），device 只按 sha16 取 blob（`etc1_store.c:114-145/294`），无反向 path 查找；转换后 payload 改变 sha，path-only nn::fs HLE 无法接回该索引。
- **结论**：nn::fs ABI 已有；但“返回转换后的任意 format”没有可拦截接缝。不能把 BC/GXM payload 冒充 TEX/ARC 交给 guest loader；ARC/TEX loader 地址/回调 = **unknown**，先定位。

### Mount name
两处共同 mount name 指针 `0x177AAE0` 已确定，但本次无 shell/脚本工具，未读其字节，**字符串内容 unknown**。父会话可用只读脚本从 main NSO 解压段读 `0x177AAE0` 起 ≤32B 确认；不要先按 `"rom"` 猜。

### 可写起步（3-5 文件）
1. 新 `src/aot/hle/fs.c`：仅 `HLE_FUNC("_ZN2nn2fs8MountRomEPKcPvj", …)` 记录 r0 字符串/r1/r2 后 `guest_sym`+`guest_call` forward 原 SDK，返回原 Result；不返回假 handle、不写 fake backend。
2. `tools/vita/gen_game.py:163-170/197-203` 把新文件加入 `NATIVE_SRCS`/`NATIVE_STRICT`。
3. `docs/status.md` 或 evidence README 记录本 ABI/unknown（非代码）。
后续功能 4/5 文件（须先定位 loader/callback）：`src/aot/hle/fs.c`（路径→只读转换文件路由 + token 表）、`src/aot/runtime/fs.c`（只读根，不恢复 RomFS）、`src/aot/runtime/boot.c`（传根）、`src/aot/include/rt.h`（若加 root 字段）、`tools/vita/gen_game.py`。在这些之前不写 file backend。

### Finding
- **P1（实现阻塞，非代码缺陷）**：ARC/TEX loader/callback 与 native index 连接 unknown；未定位前不能实现 nn::fs 文件后端。无假成功、无 RomFS、无原始 ZIP 建议。

### Merge verdict
OK with notes（只读；未写/Git/构建/生成/测试/服务/网络；无代码可合并）。
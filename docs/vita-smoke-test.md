# 资源复制与已用底座检查点说明

**游戏资源不进入VPK，交付也完全分开。** 当前VPK内部仅eboot.bin和sce_sys/param.sfo；下面两个资源ZIP都不含VPK。本程序不是原版CG／菜单第一版。用户已回传同源实机底座日志到12AAE4，父未自行部署；新TLS改动仍需新包／日志验证。

**交付节奏已调整：下一正常实机节点是原版CG→可操作原版菜单，含同步／BGM／音效。以下底座包用户已经测过，不要求每修一个bug重测；菜单集成候选尚未产出。** 本页保留资源路径／回传方式，硬件专属阻断另行集中说明目的。

## 已用底座目录（非菜单候选）

`/root/MHGU-Vita/build/vita-deploy/arbiter-caller-data-root-v1/`

| 文件 | 大小 | 用途 |
| --- | --- | --- |
| mhxx-runtime.vpk | 96366B | 新根程序，单独安装 |
| mhxx-data-resources-only.zip | 2174400664B | 完整纯资源13765文件，不含VPK |
| mhxx-data-startup-only.zip | 6296494B | 仅三启动文件的快速纯资源，不含VPK |
| data/mhxx/data/ | 完整原样目录 | 可不使用ZIP，直接复制 |

程序SHA-256：`76623850eda11f9a05ae815f1d36e81bc3fa378864b3b023a42c863ede5e4952`。

资源ZIP的SHA见同目录 `RESOURCE-ONLY-ARCHIVES-SHA256.txt`；各ZIP内有独立逐文件清单。目录里早先生成、名字没有only的混合传输ZIP只留历史，**本次不要用**。两个纯资源包任选一个，无须都复制。完整资源建议至少预留3GB空闲，在电脑解压后再传，不要求Vita解压大ZIP。

## 正确目录

```text
ux0:/data/mhxx/data/code.decompressed.bin   12996608 B
ux0:/data/mhxx/data/exheader.bin               1024 B
ux0:/data/mhxx/data/static.crs                49152 B
ux0:/data/mhxx/data/romfs/...      完整包，含隐藏.crr和全部原子目录
```

把解压的顶层data目录**按层级合并**到ux0根；或者把末级 `data/mhxx/data/` 中的资源目录放到设备 `ux0:/data/mhxx/` 下。不要再多套data，不扁平化RomFS。已有同名资源先备份，**不要删除整个mhxx父目录**，其中可能有旧日志和其他数据。

只安装本目录新VPK；旧程序读取旧资源根，不能混用。程序现在只读根三文件，romfs/复制好了但尚未挂载／使用，不代表FS／CRO／图形／音频已实现。

## 运行与日志

先保存旧日志原件，再只启动一次。首次实机行为未知，不保证达到生成测试的0x12AAE4停止点。无画面／退出本身不能单独判定成功。

回传完整原始文件，位置**仍在资源目录的父目录**：

- `ux0:data/mhxx/runtime.log`
- `ux0:data/mhxx/runtime_state.json`

若没生成，说明安装／启动表现及三个启动文件路径／大小。不要只截成功行或清除失败。

## 已验证和未验证

父真实回归675／736／388／514／138及ARM产物34均零失败；ELF已核包含新根、不含旧根，日志路径不变。三个启动文件固定SHA匹配，完整RomFS13762文件／2301600166B路径大小与源TSV一致，全部源→副本SHA相同；两个纯资源ZIP CRC通过，VPK成员独立核实。

未改原件／旧包。资源整理本身未执行guest或重验全IVFC；后续用户回传实机底座日志已另存，不作为五场景验收。完整证据在 `docs/evidence/runtime/resource-root-data-v1/`；文件／构建通过不等于游戏完成。

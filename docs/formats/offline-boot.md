# v297 启动资源的离线处理

> 下文说明基础包内部格式。v320 还需要 v319 建角覆盖包。完整命令和覆盖顺序见[资产提取](../game-assets.md)与[交接页](../mainline-handoff.md)。

在开发机用 `tools/mhxx/pack_v243_boot_resources.py` 生成含 player.mrsc 的 v293 输入包，再执行下列命令。输出文件必须尚不存在。

```sh
PYTHONPATH=build/vita-aot-deps/python-v1 python3 -B tools/vita/offline_boot.py MHGU-Vita-BootResources-v293.zip MHGU-Vita-BootResources-v297.zip
```

将输出 ZIP 的内容直接解到 `ux0:/data/mhxx/data`。不要覆盖同级的 `save` 目录。

- 本批 124 个 ARC 只保留 12 字节头和从偏移 12 开始的连续 80 字节条目。版本为 17，条目数取偏移 6 的小端 u16。保留条目中的原偏移及长度作为键的一部分。1,946 次条目引用均有 MRSC 键或以完整键的 SHA-256 命名的 TTX。CPU 资源按 MRSC 行中偏移 80 的内容摘要读取松散文件。
- 两张 MRSC 表分别有 425 和 1,081 行。每进程首次访问各表时验证全文件摘要、类型与顺序，随后在同一份只读数据上二分查找。表有变更时需同步更新工具与 native_cpu_store.c 的固定摘要及容量。独立成员读取仍检查内容。原游戏切换语言阶段可再次创建资源对象。
- main 和 sdk 的 NSO0 文本、只读数据、数据段逐段在开发机解 LZ4。比对头部 0xa0 起每段的 32 字节 SHA-256，重写 0x10 起各段的文件偏移与 0x60 起的物理长度，清除 0x0c 的低三位。保留内存偏移、Build ID 和 BSS。媒体仍由播放后端解码。

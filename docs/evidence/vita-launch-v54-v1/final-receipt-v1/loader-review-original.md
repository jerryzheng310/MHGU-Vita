## Result
两版 SELF 容器结构、TITLE_ID/SFO 与 `vita-elf-create`/`vita-make-fself` 参数一致；v94 的差异集中在几何与 `e_entry`/digest，`.sce.rel` 反而缩小 0xFC。唯一整文件级新边界是 eboot/velf 首次越过 0x0E000000（224 MiB）；镜像级新边界是 RX 1 MiB 取整 0x8300000→0x8400000、RW vaddr 0x89270000→0x893E0000、`_end` 0x895CCB14→0x89730B04。本地 SDK 没有文档证明这些是硬限制，下面给两候选及可证伪探针；同时 v53→v54 的 entry 源码也有变化，不能只归因 loader。

## Evidence
只读命令：`python3` 解析 SELF/ELF header、`arm-vita-eabi-readelf -SW`、`git diff d1aa97c 9cd03d7`、`strings/objdump`。关键原始输出：

```
v93 233727058 0x0DEE5452 0x0DEE6452
v94 235233998 0x0E0552CE 0x0E0562CE
v93 seg@0x140 0x11000 0x825DB14 1 2 ; @0x160 0x827192C 0x1F7C ; @0x180 0xA9A8790 0x353D444
v94 seg@0x140 0x11000 0x83CB0E4 1 2 ; @0x160 0x83E192C 0x1F74 ; @0x180 0xAB18710 0x353D348
```

| 项 | v93 (good) | v94 (fail) | Δ |
|---|---|---|---|
| eboot / velf bytes | 233,727,058 / 233,722,962 | 235,233,998 / 235,229,902 | +1,506,940 |
| SELF +0x18/+0x20 (u64) | 0x0DEE5452 / 0x0DEE6452 | 0x0E0552CE / 0x0E0562CE | 跨 0x0E000000 |
| SELF flags/meta/0x10/0x30 | 0xC0 / 0x600 / 0x1000 / 4 | 同左 | 0 |
| velf PH0 type/off/va/filesz | 1 / 0x10000 / 0x81000000 / 0x825DB14 | 1 / 0x10000 / 0x81000000 / 0x83CB0E4 | +0x16D5D0 |
| velf PH1 off/va/filesz/memsz | 0x827092C / 0x89270000 / 0x1F7C / 0x35CB14 | 0x83E092C / 0x893E0000 / 0x1F74 / 0x350B04 | +0x170000 / -8 / -0xC010 |
| velf PH2 type/off/filesz | 0x60000000 / 0xA9A7790 / 0x353D444 | 0x60000000 / 0xAB17710 / 0x353D348 | -0xFC |
| SELF embedded e_entry | 0x0825D1E8 | 0x083CA7B8 | +0x16D5D0 |
| native `.text` sz | 0x6F85560 | 0x6F85460 | -0x100 |
| native `.rodata` sz/end | 0x120D6E4 / 0x891935E4 | 0x137AD9C / 0x89300B9C | +0x16D6B8 / +0x16D5B8 |
| native `.bss` addr/sz/end | 0x89271F80 / 0x35AB94 / 0x895CCB14 | 0x893E1F78 / 0x34EB8C / 0x89730B04 | -0xC008 / +0x163FF0 |
| RX end / 1 MiB round | 0x8925DB14 / 0x89300000 | 0x893CB0E4 / 0x89400000 | +0x16D5D0 / +0x100000 |

补充：SELF segment-info 偏移 = velf phdr 偏移 + 0x1000；velf p_align=0x10000，SELF 内嵌 phdr p_align=0x1000（两版相同，make_fself 重写）。native e_entry 均为 0x810002ED；module info 从 0x8925D1E8 移到 0x893CA7B8，大小 0x90 不变，仍位于 RX 段尾 -0x92C。`.sce.rel` 最大重定位 offset 0x825DB08→0x83CB0D8，均距段尾 0xC，无新增 reloc 边界。

**候选 1（最高）：SELF/eboot 总大小首次越过 0x0E000000 = 224 MiB。** 原始证据：SELF +0x18/+0x20 即 velf/self size；v93 低于阈值 1,153,966 B，v94 高于 352,974 B；v88–v93 六个历史 eboot 全部低于 0x0E000000，v94 是首个高于。可证伪：对同一 v94 velf 运行 `vita-make-fself -c` 生成压缩 SELF（预计远低于 0x0E000000）；若实机启动，则文件大小/默认内存预算路径被支持；若仍报 C1-14738-3，候选 1 假。对 v93 velf 同样 `-c` 作对照，排除压缩本身不兼容。

**候选 2：RX PT_LOAD 1 MiB 取整首次到 0x8400000，RW 与 `_end` 越过 0x89600000/0x89700000。** 原始证据：RX filesz 0x825DB14→0x83CB0E4（1 MiB 取整 0x8300000→0x8400000）；RW vaddr 0x89270000→0x893E0000；`_end` 0x895CCB14→0x89730B04；`.rodata` end 0x891935E4→0x89300B9C。可证伪：保持 v54 代码，裁掉 ≥0xCB0E4（约 832 KiB，或整块 1.5 MB blob 移出 RX）使 RX ≤0x8300000；若启动，代码段尺寸边界被支持；若仍失败，候选 2 假。另可只把 RW 段改到 0x8A000000，分离“数据地址/大小”与“RX 尺寸”两个因素。

源码 caveat：v118 entry `aot_main.c` 为 d1aa97c 的 9690 B（sha c4dd…），v119 为 9cd03d7 的 8607 B（sha e674…）；`.text` -0x100、`.bss` -0xC008。`debug/aot.log` 仍为 v53、30207 B，首行 v53，不能证明 v54 进入 main。若两布局探针都失败，下一轴是 v53→v54 源码/启动路径。

父验证只读复算：
```bash
python3 - <<'PY'
import os,struct
for t,d in [('v93','build/vita-vpk/experimental-v93'),('v94','build/vita-vpk/experimental-v94')]:
 e=open(d+'/eboot.bin','rb').read(0x1000)
 print(t,os.path.getsize(d+'/eboot.bin'),hex(struct.unpack_from('<Q',e,0x18)[0]),hex(struct.unpack_from('<Q',e,0x20)[0]))
 for o in (0x140,0x160,0x180): print('seg',hex(o),*[hex(x) for x in struct.unpack_from('<QQQQ',e,o)])
 for o in (0xe0,0x100,0x120): print('ph',hex(o),*[hex(x) for x in struct.unpack_from('<IIIIIIII',e,o)])
PY
```

压缩探针（父执行，写新目录）：
```bash
mkdir -p build/vita-vpk/experimental-v94c && /usr/local/vitasdk/bin/vita-make-fself -c build/vita-vpk/experimental-v94/mhgugame-native.velf build/vita-vpk/experimental-v94c/eboot.bin && stat -c%s build/vita-vpk/experimental-v94c/eboot.bin
```

## Open questions
none
## Result
已定位到具体源 bug，并非资产损坏：`movie_store_open` 在 `movie_store.c:550-562` 把 ADTS 的 2-bit `profile`（LC=1）直接当作 AAC AudioObjectType 拼 ASC。正确值应为 `AOT=profile+1=2`；实际首帧 `audio.aac` 为 `FF F1 4C...`，C 算出 `asc_bits=0x0990`（LE `0x9009`），而 `clip.idx` 存的是 `0x1190`（LE `0x9011`）。因此所有 records 通过后，`line 562` 必然 `goto fail`；`failure` 仍是初始 `LOCAL_FORMAT`，`audio_header` 已把 `native_error` 置 0，随后 close 成功，正好产生日志的 `result=1 native=0`、`store_ptr=0`。三对象均用 `-fshort-enums` 编译，`SceIoStat`/`MovieStoreStatus` 未见 ABI/layout mismatch；header、3938 records、两文件尺寸与 host 校验一致。

## Evidence
- `/root/MHGU-Vita/src/platform/vita/movie_store.c:550-562`：`asc_bits = (profile << 11) | ...`；`profile=1`、`frequency_index=3`、`channels=2`。
- `/root/MHGU-Vita/tools/mhxx/vita_movie_store.py:543`：`audio_object_type = profile + 1`；`:837-840` 用 AOT 算 `0x1190`；`:42-44` 的 ASC 为 `0x9011`。
- `/root/MHGU-Vita/build/vita-first-native-release-v1/movies-stores-v1/movie05/provenance.json:3-8`：`bytesHex: "11 90"`, `littleEndianHex: "0x9011"`；实际 `clip.idx` byte 80 读出 `11 90 00...`；`docs/native-media.md:70` 也明确“不是 0x1190”。
- `/root/MHGU-Vita/debug/avc-abi-probe-v1.log:9`：`STORE open ... result=1 native=0x00000000`；`manifest.json`/`status.json` 的 252128、22607978、1640448、1535/2403 全部吻合。
- 最小 patch：`movie_store.c:554` 改为 `((profile + 1u) << 11)`，producer/header 不动。若仍要运行确认，只在 `:562` 前加一条 `stage=asc profile/freq/ch/asc_bits/asc_le/asc_value/asc_bytes` 日志，预期 `0x9009` 对 `0x9011`。

## Open questions
none
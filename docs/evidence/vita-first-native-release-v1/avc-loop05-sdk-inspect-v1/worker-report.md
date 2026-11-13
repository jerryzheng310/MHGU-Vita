## Result
- `avc_probe_video.c`（一次 edit）：新增两个进程生命周期 BSS `_Alignas(16)` backing（各 308/320 字节，不 free）；start 内静态 flag 仅一次 `memcpy` 完整原字节，`vs_prog`/`fs_prog` 统一指 backing，原 Check/Register/FindParameter/ID→VP/FP 与 rc 全保留；`&15`＋全 size `memcmp` 失败走现有 `avc_fail(...,0)`＋`local_failure`（无假 SDK 码）；新日志给 src/base/bytes/mod16/byte_equal、chosen_alignment=16、sdk_public_alignment_constant=none，不称 visible 或 native check 0。
- `avc_probe_main.c`（一次 edit）：仅 v5 日志路径与启动 stamp。
- `build_avc_probe.py`（一次 edit）：仅 `PROBE_NAME` v5。未执行任何编译/测试/命令。

## Evidence
- edit 输出：video “Successfully replaced 2 block(s)”；main “Successfully replaced 2 block(s) · ✓ C/C++ clean”；builder “Successfully replaced 1 block(s)”。
- 读回：`avc_probe_video.c:102-111`（注释＋两 backing＋flag）、`607-638`（一次 copy、两条 backing 日志、fail-local guard）、`639-666`（真实 Check/Register/FindParameter 仍用 typed backing 指针）；`avc_probe_main.c:91,2100`；`build_avc_probe.py:57`。
- grep：其余 standalone 仅此 TU 引用 GXP；`gxm_scene.c`/`gxm_menu.c`（accepted scene）未触碰。无 bash/编译/测试运行。

## Open questions
none
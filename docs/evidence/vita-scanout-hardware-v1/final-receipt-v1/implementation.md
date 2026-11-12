## Result
v57 最小修复完成：4 个文件各 1 次 edit（共 4 次、14 hunk），无重试。仅 `GS_IDX_COLOR` 改 CDRAM_RW `0x09408060`、payload `0x1FE000`→实际分配 `0x200000`，其余块仍 `USER_RW_UNCACHE`；colour/SetFrameBuf 失败写真实 rc+type/base/pitch/尺寸，经 static detail 过 teardown 到文字屏。`res_screen` 删除 main fallback，控制端口 `0x300`→`0` 且仅 rc>0 读 buttons；`aot_main` v56→v57 并加 LCD 行。

## Evidence
- 关键 hunk：`gxm_scene.c` L151-152、L500-557、L2686-2698、L2922-2924；`res_screen.c` L27-33、L100-133、L205-231；`aot_main.c` L1、L184-185、L206、L212；`gxm_scene.h` L244-255 仅注释，无 ABI 变更。
- 分配表：

| block | type | bytes | map |
|---|---|---|---|
| COLOR | CDRAM_RW 0x09408060 | 0x200000（payload 0x1FE000） | R/W |
| DEPTH | USER_RW_UNCACHE 0x0C208060 | 0x1FE000 | R/W |
| PACK/SKIN | 0x0C208060 | 原 0x1000 取整 | R |
| BONES/OVERLAY/UBUF | 0x0C208060 | 0x1000/0x3000/0x4000 | R |
| VUSSE/FUSSE | 0x0C208060 | 0x10000 | USSE |
| HOST | 0x0C208060 | 0x10000 | plain |

- 错误 UI：`rc=0x%08x SetFrameBuf phase=display type=0x%08x base=%08x pitch=%u %ux%u bytes=%u`；colour alloc/getbase/map 同样带真实 rc；本地 NULL guard 标 `no SDK code`；`gs_teardown` 不清 `s_fail_detail`。
- 输入：`sceCtrlReadBufferPositive(0,&pad,1)`；`rc > 0` 才读 START；等待预算未变。
- 验证：pre-edit SHA256 四项与 manifest 完全一致；post-edit SHA256：`f8dc35…`、`ca26f3…`、`17ca2c…`、`f4892c…`。只跑 sha256sum/stat/diff/grep/sed/awk；未运行生成/编译/测试/lint/Git/打包；编辑工具 C/C++ clean 不是正式编译。

## Open questions
none
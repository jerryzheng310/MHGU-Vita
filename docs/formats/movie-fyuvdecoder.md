# 原版 movie00：`FYUVDecoder` 色彩常量

以下为 MHGU 1.4.0 的原文件静态证据，不是 PSV 出画记录。main 指令用 guest 地址（NSO raw = guest − `0x200000`）；MFX 偏移是文件偏移。

- `uMovie` YUV 分支在 `0xb5b3c0–0xb5b3dc` 从渲染表读 `+0x4c08`（`0x981 × 8`），在 `ctx+0x2290` 存 `0x45684981`（低 12 位 `0x981`）。`0xb5b4f0/0xb5b5f0/0xb5b6f8` 分别给 Y/U/V 挂 `0x3cd/0x3ce/0x3cf`，U/V 取的是同一个已选 UV 纹理。
- `system/app_shader/AppShaderPackage.mfx` SHA-256 `2b80892da570f42b38dfe46b31234503af3d593eb634da10109c37534ac36627`。`+0x0c` 为 2862 条记录，`+0x10` 为字符串基址 `0x127720`，`+0x14` 起为小端 u32 记录偏移表。每条首 u32 是相对字符串基址的名字偏移。记录 `0x981 → 0xf35b4 → FYUVDecoder`；`0x3cd/0x3ce/0x3cf` 对应 `tYUVDecoderY/U/V`。另一个带 `1.402` 的 `FSystemCacheDecodeCopy` 不是这条播放分支。
- `FYUVDecoder` `+0xf3698` 有 `16, 256, .5, .5, 1.164, 1.164, 1.164`，`+0xf36b8` 有 `1.596, .391, .813, 2.018`。Vita GPU 实现按 `y=1.164*(Y−16/256)`、`u=U−.5`、`v=V−.5` 写 `R=y+1.596*v, G=y−.391*u−.813*v, B=y+2.018*u`，把偏置预合并为 3×4 系数，逐 draw 上传；不声称原指令舍入或成像逐像素相等。movie00 首个 SPS 的 `video_signal_type_present_flag=0`，不拿分辨率去猜 BT.709。

Vita 的程序用仓库自己的 `src/platform/vita/shaders/title_frame_{v,f,yuv_f}.cg` 离线编译到 `title_frame_gxp.h`，不使用原 MFX 的 GPU 指令。对应正式核验在 `build/native-title-v243/evidence/{movie-shader-source-binding,title-frame-gxp-reflection}/`。原版另一 draw 分支和与 GUI 合成仍需另行接通、验证。

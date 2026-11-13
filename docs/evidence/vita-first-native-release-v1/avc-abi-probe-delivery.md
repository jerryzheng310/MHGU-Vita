# AVC ABI Probe01（仅日志测量，等待 PSV）

本轮依据用户授权“日志探针验证视频缓存/排空ABI，可酌情联网搜索”。
不是可玩首版，不代表原版 CG／菜单、声音或 GPU cache 一致性通过。

## 文件与使用

- 程序：`build/vita-vpk/avc-abi-probe-v2/MHGU-AVC-ABI-Probe01.vpk`，35,858 B。
  SHA-256 `1f0d50e550721d2ffd7d153c759320a92d8174e8f830d1d67e953e458b4c8097`。
- 资源：`build/vita-first-native-release-v1/avc-abi-probe-assets-v1/MHGU-AVC-ABI-Probe01-Resources.zip`，24,501,758 B。
  SHA-256 `d77b0cd799edd1fa62015f36a07d848321336846616a0eadf748e828ca526bd3`。

1. 将资源 ZIP **内容解压到 `ux0:/data/mhxx/`**，得到 `data/native/probe-avc-v1/catalog.bin` 与一片完整 native store。
   最终根应为 `ux0:/data/mhxx/data/native/probe-avc-v1/`，不要多套一层 ZIP 文件夹。
2. 安装 VPK；TITLE_ID 仍为 `MHGU00071`，**会覆盖同 ID 的当前程序**，不删资源／存档。
3. 启动一次，等它自行退出。探针不绘图、不播音，黑屏是预期行为；不要将无画面当 CG 显示结果。
4. 回传 **`ux0:/data/mhxx/avc-abi-probe-v1.log`**。若卡住或手动退出，也保留并回传已有日志，缺终态不能写成成功。

日志用 exclusive create；若同名日志已经存在，先复制／改名保留旧日志再运行，不能覆盖或删原证据。
资源为原 movie05 的完整 1535 视频 AU／音频与索引逐字复制，单条真实 MVMC 表；不是完整游戏资源包。
独立 `probe-avc-v1` 子树不覆盖 production `native/media` 目录表。

## 代码与构建已核实范围

新增 `avc_probe_main.c` 和 `build_avc_probe.py`，不修改 aot_main／gen_game／已验收 GXM 场景。
独立 ELF 只编 3 个 TU：probe、movie_store、movie_catalog；166,336 B，SHA-256
`a274ec2158f7ce808908609265fa59e06f4fdaa1abac08dd96ef66969fc9d022`。
父正式 SDK 编译／链接、elf-create／make-fself 均 rc0，零编译／链接警告；不带完整 AOT archive／GID 假段。
静态复核最终 OK，原独立 BLOCK 保留。C 当前 PRIMARY LSP0；Python 保留 5 条 sys 属性与10条辅助规则发现，不能称 lint 全净。

程序 VPK 只有 eboot＋SFO，eboot 与本次 SELF 逐字一致；SFO 从实际 Scene64 VPK 提取，
`MHGU Vita Scene Probe64` 改成 `MHGU Vita AVC Probe0001`，只改变 TITLE／STITLE 的26字节，其他 SFO 字节与 TITLE_ID 不变。
ZIP CRC／资源 SHA／4 条目已核实。

三组固定测量：RGBA容量1普通提交＋Stop、容量2普通提交＋Stop、容量1增加空 AU 取输出＋Stop。
检查输入余量、真实像素写入、前后 guard、返回尺寸／pitch／crop、完整帧数与 PTS 多重集，无一帧／时间容差。
额外 Stop／AvailableSize 原型有公开真实客户端与模拟器两源依据，但实际硬件行为尚待本次日志；不调用 private Internal 接口。
自关闭日志的失败无法写回已关闭文件，进程退出码会非零；完整末行不是其自身 close 成功的独立证明。

## 原记录不改判

- 子代理曾越界做两次 clang／若干 Python 探索；clang 真实 rc 被 `head` 管道掩盖为 unknown，非正式父 SDK 证据，原临时文件／报告保留。
- 初审拦下 GetBase 失败路径重复清理；fresh 实际快照后单次修复，并补 logger 停机、资源关闭结果、空 AU unknown 时间戳。
- 父第一次 SDK 检查脚本有引号 SyntaxError，未改变已成功的 SDK 产物；v2 另行授权检查。
- 首次打包手填 Probe63 被保护检查拒绝，SFO 未改；v2 从真实 metadata 读取 Probe64 后另目录打包。

最终机器核对：`avc-probe-artifact-inspect-v1/summary.json`；SDK：`avc-probe-sdk-build-v1`、`avc-probe-sdk-inspect-v2`。

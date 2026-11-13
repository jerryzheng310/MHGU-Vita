# LoopProbe03：去除错误的 Sysmodule 查询前置门槛

用户回传 v2 日志：资源／store已经成功（1535视频、2403音频），`sceSysmoduleIsLoaded(0x54)` 返回 `0x805A1000 INVALID_VALUE`，程序主动 overall2 退出，AVC初始化和GPU预览均未开始。原日志完整保留在 `avc-loop-psv-capture-v2/`，不能写成解码器或GXM崩溃。

固定版本公开硬件客户端 Moonlight 是链接 `SceVideodecUser` 后直接 `sceVideodecInitLibrary`，main仅加载NET，没有此查询门槛。依据见 `avc-linked-bootstrap-facts-v1/metadata.json`。
本次只删除额外门槛，实际InitLibrary/Query/Create及所有错误／owner判断不变；不把INVALID当UNLOADED、不换猜测ID、不强行Load或假报ready。

- 新程序：`build/vita-vpk/avc-loop-probe-v3/MHGU-AVC-LoopProbe03.vpk`。
- **资源继续用原包，无需重传**；根仍是 `ux0:/data/mhxx/data/native/probe-avc-v1/`。
- 新日志：**`ux0:/data/mhxx/avc-abi-probe-v3.log`**。旧v1/v2不覆盖；同名v3旧日志需先复制／改名保留。

安装后先执行原3组日志测量，安全完成后循环显示真实movie05；START退出，目前无声音。提前退出也回传已有v3日志。
TITLE_ID仍MHGU00071覆盖同ID程序，不动数据；SFO仅TITLE/STITLE改Probe0003，其余字节不变。

6TU严格SDK编译／链接、elf-create／make-fself／VPK检查通过，原冻结GPU源码未改；**尚未实机复测，不是CG音画／菜单／可玩首版验收**。
精确SHA／路径：`avc-loop03-artifact-inspect-v1/summary.json`。

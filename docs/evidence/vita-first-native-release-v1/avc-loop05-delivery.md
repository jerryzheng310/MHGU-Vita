# LoopProbe05：稳定对齐原 shader 程序数据

v4黑屏的直接证据：GXM/context/扫描输出/staging/patcher创建成功，首个VS `sceGxmProgramCheck` 返回 **0x805B0005**；本机SDK定义为 INVALID_ALIGNMENT，尚未绘制。v4独立AVC已595次Decode全0、593条像素写入，但这是未完成A组的prefix，非三组/排空/显示验收。

父对实装v4 ELF正式nm：VS原数组 `0x810112f6`（%16=6），FS `0x8101142a`（%16=10），两者连4字节也未对齐。
裸constchar数组没有声明对齐。接受场景的同一数据引用当前靠布局通过，不因此去动已验收图形。

本版只在独立 `avc_probe_video.c` 建立进程生命周期16字节对齐BSS副本，完整复制原308B VS/320B FS一次。
Check/Register/FindParameter统一用这些typed指针，VP/FP使用原真实注册结果；全size memcmp与指针对齐检查失败会拒绝，真实Check不绕过、不强报0。
GXP字节、shader、绘制参数、fresh V/F uniform pair、provider/扫描输出/owner、ABC输入／计数／Stop、全像素检查、日志batch、循环节拍均不改。
SDK没有公开program minimum alignment=16常量，本版**选择16**，不编造‘已证明最低值’；actual hardware Check和显示仍待回传。

程序：`build/vita-vpk/avc-loop-probe-v5/MHGU-AVC-LoopProbe05.vpk`。
**原资源继续用，无需重传**；root仍 `ux0:/data/mhxx/data/native/probe-avc-v1/`。
新日志：**`ux0:/data/mhxx/avc-abi-probe-v5.log`**，保留v1–v4；同名旧v5须先复制／改名保留。
仍是首个合格实际解码帧即尝试显示，A/B/C显示期间不锁source节拍，完成后原片循环，START退出循环，目前无声。
请回传v5日志及画面方向、颜色。

父已核实际关键hunk、6TU严格SDK编译/链接0warning、主LSP两文件clean、ELF两BSS backing地址%16=0、ELF中原GXP全字节SHA与接受版一致、velf/SELF/VPK/CRC与SFO其它字节检查。TITLE_ID仍MHGU00071，TITLE/STITLE为Probe0005。
这不是实机Check成功／可见性／CG音画／菜单／可玩首版验收。

原日志/错误/未对齐ELF证据：`avc-loop-psv-capture-v4/metadata.json`；本版精确SHA：`avc-loop05-artifact-inspect-v1/summary.json`。

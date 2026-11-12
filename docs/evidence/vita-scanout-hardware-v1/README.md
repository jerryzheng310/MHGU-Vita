# Scene56 LCD 提交故障与 Scene57 修正

## 已观察到的PSV事实

`capture-v1/`保存用户新给的实机aot.log、模拟器aot1.log原始字节及来源/hash/mtime。
实机是v56：46张`InitSwizzled`均返回0，tex0地址707be000等于staged base70500000＋offset2be000。
绘制调用未报告错误，但`SetFrameBuf`返回80024003，`presented 0 frames`；这不是纹理初始化失败，也不是画面验收。

SDK `psp2/kernel/error.h:50`定义该码为`SCE_KERNEL_ERROR_VARANGE_IS_NOT_PHYSICAL_CONTINUOUS`，不是“无效内存类型”。
原颜色缓冲由普通`USER_RW_UNCACHE`分配，不保证整个地址范围物理连续，虽能GPU映射，仍被LCD扫描输出拒绝。
同一实机的错误文字屏使用CDRAM，base61100000，pitch960／960×544／A8B8G8R8／NEXTFRAME，显示成功。
只读分析原文保留在`final-receipt-v1/readonly-review.md`；其中建议的未实测PHYCONT备用路径未采用。

## 修正边界

- 仅`GS_IDX_COLOR`改用`USER_CDRAM_RW`（09408060）。有效图像0x1FE000 B，按256 KiB取整分配0x200000 B；
  block.bytes记录实际分配值，map/unmap/free仍按原所有权管理，READ/WRITE映射不变。申请失败明确报错，不回退散页主存。
- depth／pack／skin／bones／overlay／ubuf／USSE／host继续原main-memory分配，不把所有GPU内存搬进CDRAM。
- pitch960、960×544、像素格式、颜色缓冲个数、Finish后SetFrameBuf的顺序均不变。
- 颜色申请／映射／显示失败将真实rc和type/base/pitch/尺寸传给现有文字错误屏；本地空指针校验明确无SDK码。
- 错误屏也不再尝试无法保证连续的普通主存fallback。控制器端口0x300改0，rc>0才读按键；等待预算不变。
- 纹理工具、生成header及完整native pack与v56实际hash相同，不重新生成、不重排资产、不改UV／绑定／pose／相机。
  v56的46张纹理描述符成功不能扩大为Morton采样画面或身体／骨线实机通过。

## 父会话正式检查

所有正式命令由`evidence_run.py`单次新目录执行，无超时、自动重试或清理。

| 目录 | rc | 内容 |
| --- | ---: | --- |
| `texture-preservation-v1` | 0 | helper／packer／header及18,993,152 B v56 pack hash未变 |
| `archive-v1` | 0 | 新v124完整414对象，compilerRc全0、零警告 |
| `link-v1` | 0 | 轻量诊断仅三个图形对象，无game表／生成代码，entry零警告 |
| `elf-create-v1`、`make-fself-v1`、`vpk-v1`、`artifact-inspect-v1` | 0 | SELF／版本和模式闸门／ZIP CRC／内eboot一致；SFO仅标题变化、ID不变 |

VPK：`build/vita-vpk/experimental-v97/MHGU-Scene57.vpk`，12,549,535 B，TITLE_ID `MHGU00071`。
SHA-256 `78fba36df4391ba4ad2f4b3822fd7c52204cb007e9a2aea0bbc3572a5413dc99`。
SDK链接、源码hash与详细产物值见`final-receipt-v1/`、`artifact-inspect-v1/summary.json`。

**Scene57 CDRAM分配、SetFrameBuf成功及实际画面仍待PSV确认**。旧v56为0帧，不改判；模拟器通过不是硬件通过。
原始资源、用户WIP、旧包、旧失败与旧日志均保留；没有改资源根／SFO权限／heap／设备配置。

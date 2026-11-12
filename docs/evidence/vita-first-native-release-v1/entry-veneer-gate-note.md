# 入口检查的直接调用假设修正

`build-and-census-review-v1`断言失败：检查只接受main中的`<rt_boot_start>`，而实际链接器生成了长距离ARM/Thumb veneer。
失败保留，不改源码、不改SDK结果。`entry-call-diagnosis-v1`实际main在`0x81000520` BLX到`__rt_boot_start_veneer`。
`veneer-and-census-diagnosis-v1`确认该桩：LDR相对字、ADD PC、BX；`0x813f9704+12+0x06b786c5=0x87f71dd5`，
清Thumb位即实际`rt_boot_start=0x87f71dd4`。不是单靠符号存在证明调用。

父授权新的v2检查：核实际veneer指令与literal目标，再核main/符号/注册表等原要求；原v1不改判。

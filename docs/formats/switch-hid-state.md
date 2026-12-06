# 本标题 Switch HID 客户端状态边界

适用输入：MHGU 1.4.0 AArch32，main base `0x200000`、sdk base `0x2400000`。仅记录已核实字段／跨度，不按其它 SDK 版本推断。

## KeyboardState：客户端为 0x30，不是 0x38

- 导出 `_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE`：SDK `0x26552d4`，调用 detail `0x2642c34`；后者对客户端输出执行两次 24B 拷贝，数组状态步长为 **0x30 B**。
- HID 共享 ring 元素步长 **0x38 B**，包含独立 8B 原子序列保护；不能把整个 ring 元素当客户端输出。
- main `f_da36d4` 先保存 6 个寄存器（24B），再分配 `0x130` 局部区，传 `sp+0x100` 给 GetKeyboardState；输出区恰为 `[sp+0x100, sp+0x130)`。键 bitmap 在该输出的 `+0x10..+0x2f`；前 16B 元数据不在此细分猜测。
- `sp+0x130`、`sp+0x134` 已是保存的 r4／r5。旧 HLE 写 0x38，确定越界清零两者。返回 `f_da3b60` 后读 `[r4+0x120]`，与 v255 的 `ld32 guest 0x120` 故障、配对 ELF 的 native frame `0x847d9b0f → f_da3b60` 一致。
- 日志 parent sp=`0xefffdb10`，由原指令静态回推 child sp=`0xefffd9c8`、输出=`0xefffdac8`，旧写入结束=`0xefffdb00`；正确结束=`0xefffdaf8`，恰不触及保存寄存器。这是静态栈区间核算，不是运行 guest 的夹具。

Vita 无附加硬件键盘时，现有空状态策略不变：只写 **0x30** 个零字节，不伪造键、连接状态或 sample 进度，不改 guest 寄存器，不关闭原调用。本接口独立于 `nn::swkbd::InlineKeyboard` 的可选初始化；后者失败分支不是本次越界的修法。

只读基准 `references/MHGURecomp/runtime/hle/input.c` 也写 0x38，本标题客户端证据与之冲突，因此仅修 Vita 适配，不改基准／NSO／generated C。不能把“沿用基准”当作此 ABI 已正确的证据。

## 证据与边界

- `build/native-title-v243/evidence/v255-run-capture-v1/`：本次用户日志原字节／mtime／SHA；已越过预选账号，且出现 v255 的原 graphics 点准备 GXM 日志，之后在键盘轮询返回时故障。
- `v255-fault-identities-v1`、`v255-keyboard-abi-v1`：配对 ELF 定名、实际 SDK exports 与静态栈区间。
- `keyboard-state-size-before-v1`：编辑前实际源字节与限定 GO。
- `keyboard-state-size-{review,archive,production-link,inspect}-v1`：仅 input.c 的输出长度有行为变化，435 ARM 对象严格构建、无强未定义符号，629 HLE／27 服务名称不变；真实新 handler `0x87f72d7a` 在调用 `mhgu_aot_write` 前执行 `movs r2,#48`。
- 修复源码 `5220850`、正常启动包 v256／01.13 在 `build/native-title-v243/vpk-v16/`；`delivery-v256-verify-v1` 核对 VPK CRC 与原字节复制的配对 ELF。旧 v255 配对文件保留，新包未收到用户成功运行确认。

这里只证明该越界的原因与修复边界；不把此证据写成原厂牌／movie00／可操作菜单的实机成功。

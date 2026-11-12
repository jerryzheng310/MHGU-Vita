# 原shader与模拟器路径的离线核对

本轮不需用户上机、不改变shader字节，用于拦截未经核实的修复假设。

## 已确认

- `prepare-v1`保存项目原CG／GXP实际字节、hash／mtime及已存在工具链identity。
- `vertex-recompile-v1`、`fragment-recompile-v1`经当前shacc_host实际执行SceShaccCg3.0，rc0、diagnostics[]。
- `byte-comparison-v1`确认：VS308 B、FS320 B与旧GXP及内嵌header**逐字节相同**；没有据此替换header。
  VS SHA `c54bb840…`，FS `68adc681…`，完整值在comparison.json。
- 容器14是default-uniform容器标签，显式buffer槽0..13；v63误判0/default导致的回归已单独撤回。
- 原sampler资源0与绑定0、attribute位置/UV的资源索引及原上传16/4没有查到可证编号错误。

## 为什么模拟器正常不等价原生正确

`emulator-source-v1/`仅保存一次公开上游Vita3K SceGxm模块参考及URL/hash，**不是用户模拟器精确revision的直证**，也未作为VPK源码输入。

- Reserve立即选择default指针并设置reserved标志；SetDefault主要覆盖指针；Draw后推进ring。
- uniform在Draw时从guest指针和长度交给host renderer，texture在Set时值拷贝；这个模块没有对应真实原生PDS交付的验证。
- 因此它不能验证固件PDS／原生reservation的所有约束。但不能据此断言已找到导致本例差异的唯一行为。
- SetDefault在该模拟器实现里**不会取消reserved标志**；父不把“native一定取消”写成已证事实。

## 不采纳的报告强断言

三份原始报告在`review-records-v1/`。其中将clean-room编译器的profile覆盖／未验证USSE解码，与真实SDK编译产物混为一谈，
不能据此声称原VS机器码错误或改成float3／9指令就能修复。原shader本次始终由真实SDK模块编译，且输出精确复现。
“没写API即默认错误”“ProgramCheck0证明GPU正常”“未见样本即全帧零fragment”等排他性判断也不采用。

唯一进入候选整改的依据是原生工作参考的逐Draw Reserve→写→Draw流程与现有reservation共享／提前覆盖形态；
原生额外SetDefault的副作用仍unknown，候选不是已经证明的黑屏根因。
实际实现与独立复核见[per-Draw生命周期候选](../vita-uniform-lifetime-v1/README.md)。

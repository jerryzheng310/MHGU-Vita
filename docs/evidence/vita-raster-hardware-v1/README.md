# Scene58 实机无颜色改写采样与 Scene59 输入可见性修正

## 原始实机证据

用户报告Scene58“问题依旧”，此前已明确整屏纯黑、无右上角图标。`capture-v1/`保存原始`debug/aot.log`、实际hash/mtime和出处，版本头确为v58。

- front/back为`61100000`与`61300000`，f0/f1交替，f60请求地址与IMMEDIATE查询一致；等待返回0。
- colour surface data/stride与目标块一致。f0/f60各9次GPU Copy及TransferFinish均0。
- 两帧各576个**实际采样像素**全为CPU清屏字`1E1E1E1E`，blackRGB=0、other=0，hash均`997a9ac5`。
- sky-ready=1不等于实际发出了Draw；旧日志的`draw=0`只是buffer索引，不是Draw提交数。

这证明预期全屏天空没有改写这些采样区；**不是全帧扫描，不宣称任意位置均零fragment**。
不能再只围绕LCD地址、贴图或相机猜改；3D指令、uniform可见性和光栅状态仍需区分。

## 复核结论与边界

`review-records-v1/`保留五份原始只读报告，父不照单全收：

- 静态天空vertex/index/纹理位于mapped UNCACHED块，未看到输入地址越界；这不证明GPU实际执行。
- GXP与历史正式编译记录一致：实际SceShaccCg3.0 ARM ELF由oracle harness执行，不是按语料返回模板；没有重新编shader或复制第三方数组。
- shaderpatcher USSE map offset原值直传、分配回调NULL，未发现应用漏加偏移；内部硬件entry可见性仍不能只凭rc0证明。
- 前一输入报告把patcher的UBUF当作default uniform所在位置，结论**不成立**。Reserve default uniform来自context rings。
- 四个GPU context ring原请求cached `USER_RW`，应用在目标平台代码中无缓存维护；静态输入却是UNCACHED。
  SDK头没有说明内部是否flush，所以这是具体的可见性风险，**不是已证明唯一根因**。
- 未写stencil、clip等并不能证明默认状态错误；“几何必定无懈可击”“唯一剩shader”等排他性判断不采纳。
- cache只读任务报告扩大到递归`src/`搜索，越过指定文件范围；该偏离原样保留，不将其包装为全仓验收证据。

## Scene59 精确范围与撤回

1. 仅VDM/VERTEX/FRAGMENT/USSE四个context ring改请求`USER_RW_UNCACHE`；CPU HOST仍`USER_RW`。
   尺寸、GPU attrs、provider、初始化flags不变，无cached回退。与本机参考的一般GXM分配约定一致，不借用其shader或游戏代码。
2. 按用户“有害猜改记得还原”的要求收窄：撤回v58显式opaque BlendInfo为SDK原`NULL`默认；撤掉启动额外blackout。
   暂停稿中的stencil／viewport-enable／region-clip／colour SetClip写入及默认值拒绝也全部撤出，**未进入交付包**。
   这是撤回未证实必需的覆盖，不伪称已证明它们有害或解释了全部黑屏。
3. 保留有独立依据的纹理原生布局、mapped地址、连续CDRAM、双buffer交接与退出所有权保护。
   teardown blackout及失败保留机制不删；资产、UV、权重、pivot、相机、shader字节均不改。
4. 七个实际Draw调用点统一经唯一SDK Draw wrapper计数，frame0/60输出总调用／成功／索引数、sky调用及地址。
   `lastRc`仅在有实际调用时解释为最后调用值；计数为零时初始化值不作SDK调用证据。提交成功仍不是像素执行证明。
5. ProgramCheck打印真实SDK rc，非零拒绝；USSE记录base/map offset及实际分配byte数；colour clip/enabled只读。
   这些新读数**尚未在PSV采得**，主机构建不代替ProgramCheck或硬件执行验收。
6. 运行日志改称“SDK framebuffer submissions／not visual acceptance”，不再以自动“scene shown”字样误导验收。

首次writer已写C时收到收窄消息，即停，未自行回滚；父保存`before-narrow-fix-v1`实际盘面并重新GO后精确移除。
各最终文件一次edit完成，无生成／编译重试。前后真实快照、原始停止及收口报告均保留。

## 正式主机检查与交付

`source-contract-v1`、`archive-v1`、`link-v1`、`elf-create-v1`、`make-fself-v1`、`vpk-v1`、`artifact-inspect-v1`均rc0。
414个对象及entry零警告，诊断ELF只抽取三个图形对象、无游戏表／生成代码／强未定义。
LSP本轮2文件确认无error，1文件未确认，不能说三文件均LSP通过；严格Vita交叉编译单独通过。

v56 native blob完整18,993,152 B保持`d1ccec9f…`，ELF中逐字节一致；ZIP CRC、内eboot一致、SFO只TITLE/STITLE变化，ID仍`MHGU00071`。

- 包：`build/vita-vpk/experimental-v99/MHGU-Scene59.vpk`，12,555,952 B。
- SHA-256：`e2f3af8bb051966fec506c11669c1933bdc644035921828951200077f06b24c8`。
- 详细产物见`artifact-inspect-v1/summary.json`，源／归档／ELF及停止报告见`final-receipt-v1/`。

## v59 后续实机反证

用户确认v59仍全黑；随后提供的模拟器v59正常显示，但两者都报576清屏采样、同hash。
两者55次Draw及ProgramCheck均0。**不能再单靠此回读通道认定实机无光栅输出**，缓存改动也未解决黑屏。
成对原始日志、解释修正及只读复核见[v59-pair-capture-v1](v59-pair-capture-v1/README.md)。
此前硬件未验状态仅是出包时事实；当前v59已确认视觉失败，v58失败不改判。本轮不追加猜改或新包。

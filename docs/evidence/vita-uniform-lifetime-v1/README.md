> **2026-11-12 更新**：v64 已在实体 PSV 显示原龙／地图／天空贴图，用户确认正常；当前证据见
> [vita-native-scene-accepted-v64-v1](../vita-native-scene-accepted-v64-v1/README.md)。下文保留
> 发布前的候选判断与失败记录；组合修复已实机验证，各子改动未独立因果隔离。

# Scene64：原Draw的default-uniform逐次预留生命周期候选

## 范围

从已恢复的v62实际源码开始；v63错误container映射、自有UB尾页与中心控制不恢复。
用户要修复原实机黑屏，本轮不新增shader、buffer、交叉控制、phase或测试工程。
两个已在PSV确认的v62控制原样保留，但它们不是交付目标。

## 原形态与本次整改

原生工作参考为每Draw Reserve→写数据→Draw，仅自有持久UB使用SetDefault；
公开模拟器Reserve已经选择default指针，SetDefault仅同指针赋值，没有证明其在native上的副作用。
所以本轮**不是**把删13个调用说成已证根因，也不是称删调用本身改变了模拟器语义。

原骨线两次Draw共用一次V/F预留；gizmo顶部V预留在有背景时尚未Draw就被另一预留覆盖，三轴还共用V预留。
本轮选择明确的逐Draw预留模式，消除上述混合生命周期，而不猜容器标签：

- 唯一`gs_reserve_draw_uniforms`：ReserveV→写原mvp16→ReserveF→写原tint4，直接供下一次真实Draw使用。
- 原13个SetDefault显式重绑删除；default容器仍14，不作显式槽映射、不新增任何container分支。
- mesh每Draw、actor每batch、sky各一对；bones LESS和ALWAYS各一对；gizmo背景一对、每个轴各一对。
- 删除无人消费的gizmo提前预留，轴循环无论有无背景都各自准备V/F。
- 保留所有原matrix／tint值、geometry／stream／texture／program／Draw顺序和深度策略。
- 成功预留两stage后才递增completedPairs，frame0/60记录，不硬编码55作拒绝guard；不把此数当GPU执行证明。
- SDK非0原值返回；rc0但指针NULL是明确本地拒绝，沿用已有local refusal1，不伪造SDK DRIVER错误。

这是生命周期明确化的**修复候选**。缺少native内部实现直证，不能宣称旧共享／重绑已经被官方文档证明为非法，
更不能预先认定本轮已解决黑屏。独立review区分了‘删调用在emu等价’和‘逐Draw生命周期版非等价’；原始报告保留。

## 不变边界与证据

- `source-contract-v1`确认Draw参数、depth状态顺序、green Fill／Copy参数逐字不变；
  两marker／probe／teardown／shader初始化函数体也逐字相同。
- 原GXP和新constant GXP均与ELF内完整字节匹配，原308/320 B程序还经实际重编精确复现。
- v56完整asset blob SHA保持`d1ccec9f…`且ELF包含；header、pack工具、native provider及资产未改。
- UBUF仍0x4000、PB仍1MiB，四ring／双CDF／stencil／clip／region／viewport策略无新增改变。
- 无v63中心控制；原55Draw+独立control1仍56，不增加Draw。

`archive-v1`、`link-v1`、`elf-create-v1`、`make-fself-v1`、`vpk-v1`、`artifact-inspect-v1`均rc0，
414对象及entry零警告；诊断ELF只抽取三个图形对象，无game表／生成代码／强未定义。
LSP2文件确认、1超时未确认，不能称三文件LSP全通过；严格Vita交叉编译单独通过。

父review拦下注释错写default槽0..13、以及新增local2未被上层识别的问题，fresh实际副本／GO后只改注释和复用local1；
无编译／生成失败重试。源与两次写入报告及独立review见`final-receipt-v1/`。

## 产物与用户验收

- `build/vita-vpk/experimental-v105/MHGU-Scene64.vpk`，12,559,794 B，TITLE_ID `MHGU00071`。
- SHA-256 `3a712c46624dab9bee0c189872278a29a7f1aa1e7cea56bed1f03894eb7e3fd2`。
- SFO取实际前包Scene63 ZIP的已核标题元数据，只有TITLE／STITLE变更；**未复用其已撤回的代码或eboot**。
- ZIP CRC／内eboot一致通过，详情见`artifact-inspect-v1/summary.json`。

此包判断目标是**原龙／地图／天空是否恢复**，不是再验一个新标记。
运行约10秒回传v64完整日志，特别是uniform reservations completedPairs及原scene情况。

**发布前状态**：以上文字写于 v64 上机前，当时尚无 v64 实机结果，原黑屏根因未确认；主机通过或原控制
可见不能改写为修复成功。

**后续结果（2026-11-12）**：v64 在实体 PSV 显示原龙／地图／天空贴图，用户确认正常；组合修复已实机
验证（56 Draw 成功、55 原 Draw pair），但单一根因仍未隔离，旧失败记录不改判。证据见
[v64 验收](../vita-native-scene-accepted-v64-v1/README.md)。

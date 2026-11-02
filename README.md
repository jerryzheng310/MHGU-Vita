# MHGU-Vita — 原版MHXX（3DS）到PS Vita的静态原生移植

**路线：逆向原版引擎的函数、数据与控制流，静态还原／转换为代码，由VitaSDK编译为PSV原生程序。** 不使用JIT，不把逐指令3DS解释器包装成静态引擎，不以替代引擎、串流或伪菜单交付。

## 目标与现状

第一版：**原版CG → 菜单 → 选档 → 创建角色 → 进入村庄**，包含CG音画同步、菜单／村庄BGM与必要音效。图形走PSV GPU／原生GXM，shader本项目重写，不用CPU软件渲染替代。

**目前没有可玩的第一版，也没有菜单候选。** 现有Vita构建仍链接运行时取指／解码的A32后端，原生替换尚未完成。该后端保留作历史／宿主对照，不再按补指令或服务停点扩展为产品；待补的349读取观察器组暂停。

首个有界SDK原生切片已通过内部验收：两个原函数的19条指令＋2字面量已静态还原为普通C，**187项受控宿主检查、0失败**，VitaSDK ARM对象／可重定位链接和符号门禁通过，不依赖旧执行器。源码与溯源见[原生切片](src/recompiled/README.md)。它没有生产服务绑定或游戏入口，不是引擎玩法已恢复；当前游戏程序也尚未改为此路线。下一步核实外层调用链并连接真实原生平台实现，见[计划](docs/psv-port-plan.md)。

下一正常用户实机节点仍为**原版CG→可操作原版菜单，含同步、BGM／必要音效与GXM画面**，不按单bug或函数停点反复发包请用户测。

## 资源与交付

- 游戏资源统一外置 `ux0:/data/mhxx/data`；日志在父目录 `ux0:data/mhxx`。
- 程序VPK与纯资源ZIP／目录分开，用户原始资源不进VPK，资源包也不夹带VPK。
- 当前加载器只读三启动文件，完整RomFS／CRO、CG、音频、图形、输入与存档尚未贯通；目录复制不是游戏运行验收。
- 本次路线调整不覆盖资源、用户debug、旧包或历史失败，也不请求重新安装旧测试包。

## 历史检查点，不是静态引擎验收

- 用户旧底座实机日志绑定source `927ff6969695f59f7ad69abed951b745fa1549db27d64b0e4dd92cdb04b420b1`，只到`0x12AAE4`，不是游戏画面／音频验收。
- 新服务解释后端候选曾有**5407项宿主检查、0失败**；后补覆盖仅C11语法检查，整项未验收、未提交。这不是原镜像、静态原生引擎或新设备执行。
- 旧已接受map基线及各自ARM结果见[历史接受记录](docs/evidence/runtime/srv-bootstrap-c-v1/map-accepted-result-v1.md)，不能绑定到新工作树。
- 历史资源目录／程序包在 `build/vita-deploy/arbiter-caller-data-root-v1/`；文件身份与用户日志说明见[状态](docs/implementation-status.md)、[历史复制指南](docs/vita-smoke-test.md)。旧96366B底座VPK不是菜单候选。

## 文档与执行规则

[要求](docs/requirements.md) · [当前计划](docs/psv-port-plan.md) · [实际状态](docs/implementation-status.md) · [本机环境](docs/vita-environment.md) · [变动记录](docs/changes.md) · [AGENTS](AGENTS.md) · [文档入口](docs/README.md)

复杂编程／调试交DeepSeek，简单局部任务交Qwen3.8 Flash且**每次显式`:xhigh`**；27B停派，父会话审查与正式执行，不改全局配置。已有文件先保存实际字节／SHA／mtime，失败保留；每项完整验收后独立commit，不夹带未验收运行时代码，不擅自push。

原始字节分析、生成宿主验证、交叉编译与设备运行分别记录；不以测试数或VPK存在冒充游戏进度，不承诺未经实测的工期／帧率。部分本地资料未纳入版本控制，干净克隆不一定齐全，不通过改忽略规则掩盖。

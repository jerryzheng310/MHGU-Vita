<!-- HISTORICAL SNAPSHOT, NOT CURRENT INSTRUCTIONS. Original docs/memory.md before offline-only policy consolidation. Relative links resolve from original docs/. SHA256 29fcfbcf133a22ff496591459f9d9bf7a251fd8821d9e9b0ddccde195fe0effa -->

# 内存与显存

两本账都来自真机：`BUDGET_INFO`（崩溃转储）给分区预算，构建产物给代码体量，设备日志给授予结果。

## 1. 分区预算（实测，两次转储一致）

| 分区 | 地址空间 | budget | 另一字段 |
| --- | --- | --- | --- |
| `ScePhyMemPartGame` | 1280 MiB | **256 MiB** | 232.6 MiB |
| `ScePhyMemPartGameCdram` | 512 MiB | **112 MiB** | 75.25 MiB |
| `ScePhyMemPartPhyCont` | 1062 MiB | 26 MiB | 26 MiB |
| `ScePhyMemPartGameCDialog` | 1096 MiB | 9 MiB | 8.8 / 7.2 MiB |

交叉验证：转储的主存余量 232.6 MiB 与 Vita3K 报的 `user_rw` 空闲 237 MiB 相差 4 MiB。
Vita3K 只能证明代码路径与用量形状，证明不了真机预算内成立。

## 2. 运存（256 MiB）

| 项 | 占用 | 依据 |
| --- | --- | --- |
| 游戏 AOT 代码 `.text` | **111.5 MiB** | 实测（v67 ELF） |
| `.rodata` ／ `.bss` | 1.1 ／ 3.2 MiB | 实测 |
| 系统／模块映射 | ~23 MiB | 实测（dump 时空闲 232.6 vs 预算 256） |
| 原生运行时、线程栈、libc 堆 | ~14 MiB | 假设（单栈 256 KiB 实测） |
| 可给 guest 堆＋池 | ~117–230 MiB | 差额；两种口径未定（见下） |

**口径风险**：转储读数发生在崩溃时刻，无法确定 115.8 MiB 代码是否已记账。真机跑一次启动日志的
`[os-mem] … bytes of user memory free now` 才能确定；Vita3K 的 200 MiB 不能外推。

`eboot.bin` 未压缩 215.9 MiB（VPK 内 75.9 MiB），运行时占用约 115 MiB —— 这已经吃掉近一半预算，
所以"多申请一点"没有空间。

## 3. 授予策略：不被拒绝是硬要求

游戏要的三笔水库是硬编码常量：891,289,600（850 MiB）、524,288,000（500 MiB）、67,108,864（64 MiB），
加上 `SetHeapSize 0xC000000`（192 MiB）。这些在 Vita 上不可能满足，而**拒绝的代价是实测过的**：
500 MiB 池被拒 → `SetBuffer(obj, NULL)` → `+0x58 = NULL` → 容器查找穿过空表 →
`st32 failed at guest 0x0`。所以策略不是"如实失败"，是"给真实块并让越界可测"。

三条机制（已实现，`src/aot/hle/os_mem.c`、`src/aot/runtime/kernel.c`）：

1. **额度上限**：每次请求按实测空闲重算（不用启动快照），扣 keep-back（池 8 MiB、堆 32 MiB），
   池按份额、堆按 3/4 份额授予。
2. **短授予**：`new_size = 已授予 + 份额`，日志同时打请求值与授予值（`SHORT GRANT`／`SHORT GROWTH`）。
3. **守卫间隙**：堆顶与池尾之后不映射 4 MiB，越界写变成带地址的 fault，而不是踩坏邻居。

实测一轮（v51）：9 个池请求全部非空、零拒绝（64→32 MiB、120→16 MiB、500→2 MiB、20→2 MiB、850→2 MiB），
`[set] cmd 5` 通过，空指针链消失；堆 126,197,760 授予下**启动期实际只用 64 KiB**，池 32 MiB 只用 256 KiB。

**不做"稀疏内存"**：Vita 无按需分页、用户态无缺页回调、AOT 是裸指针访问，首次触摸才提交在用户态
不存在。真正的机制是显式驻留集＋有界 blob 缓存＋额度上限与守卫间隙。

## 4. 显存（112 MiB）

| 项 | 占用 | 依据 |
| --- | --- | --- |
| 显示双缓冲 960×544×4×2 | 4.18 MB | 计算 |
| 深度／模板 | 2.09 MB | 计算 |
| GXM 上下文／shader patcher／内部池 | ~6 MB | 假设 |
| 纹理上传暂存 | 4 MB | 假设 |
| **纹理** | **80 MiB**（32 MiB 预留）或 96 MiB（16 MiB 预留） | 差额 |

纹理档位与格式容量见[纹理路线](textures.md)。MSAA 关闭，理由是对 112 MiB 的算术：
4× 会把色＋深一对从 4.18 MB 推到 16.72 MB，纹理预算降到 82 MiB 以下。

## 5. 流式与驻留

- 资产全部离线预处理，显存账本在构建期结清（超预算即构建失败），运行时只做等值校验。
- ux0 按 20–40 MB/s：一个 60 MB 场景约 1.5–3 s 读盘，可放进加载屏；帧内不读盘。
- CG 播放期间暂停场景预取，否则音画不同步。
- 读盘不得阻塞渲染线程：独立 loader 线程＋环形暂存缓冲。

## 6. 待测

1. 加载期重定位临时峰值（RAM 侧最大未知）。
2. `ngx_start` 前后空闲 CDRAM 差值（= 真实预留，决定纹理预算是 80 还是 96 MiB）。
3. 游戏每次／每场景的资产请求率（决定预取窗口与加载屏频率）。
4. 真实同场载入清单（现在只有"最重模型"上界，不是 SDL 实际载入集）。

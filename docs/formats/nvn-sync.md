# NVN 首帧同步边界：未挂 fence 的对象不是致命异常

## 本次真实故障

用户回传的新日志已越过 `GetKeyboardState`，继续到 Npad、原 movie capture 和 renderer 收尾；不是旧 v255 的 guest `0x120` 越界。终点是：

```text
nvnSyncWait(2fc23fb8, timeout 18446744073709551615)
FATAL: nvnSyncWait: no real event proof
lr=00dc056c r4=2fbf0060
```

- `0x2fbf0060 + 0x33f58 = 0x2fc23fb8`：这是原 renderer 两槽帧 sync 中的一项，不是 hid style 事件。
- 完整 trace 在此之前有 3 次 SyncInitialize、1 次 WindowAcquireTexture，**没有 QueueFenceSync 或 CommandBufferFenceSync 调用**。Window 的 acquire sync 和这两个帧 sync 不应混同。
- 原 `main_218.c:f_dc0524` 在 multi 模式等待 `renderer+0x33f58+64*(index^1)`；LR `0xdc056c` 后立即用新参数覆盖 r0，**不判断 SyncWait 的返回值**。后续是原来的 fence／present／acquire 路径，不是另写的启动流程。
- 此次本地 `vpk-v16/` 交付目录已不存在，原因不作推测；保留的 `keyboard-state-size-v1/production/mhgugame-native.elf` SHA 仍为 `a1fce6fec8d980ef5ba34c4b354c8821da98e9b57a83d09bcb6d3575ac3bf550`。日志原件及身份检查独立保存，不拿旧日志冒充新运行。

## 返回和对象语义

`NVNsyncWaitResult` 是独立枚举，不是 Horizon Result：0=ALREADY_SIGNALED、1=CONDITION_SATISFIED、2=TIMEOUT_EXPIRED、**3=FAILED**。

对于已成功初始化、guest 身份吻合、LIVE／published、拥有真实 event、没有 event 操作占用的 sync，若 `source_kind==NONE && signal_revision==0`，表示尚无 fence／acquire producer：

- 任意 timeout（包括 0 和全 1）均立即返回 **FAILED=3**；不是等超时，更不是 ALREADY_SIGNALED。
- **不设置 native event、不增加 signal revision、不构造 queue/window proof、不调用或冒充 GXM Finish**。限频记录 guest、handle、timeout、caller；计数在表锁内，LOG 在锁外。
- 无效 handle、不同 guest、finalizing／未发布、event busy／不一致状态，不因这条规则得到假成功；原 fail-closed 检查保留。
- 有已发布 producer 的 sync 仍须通过原 lifetime／revision 检查和真实 `sceKernelPollEventFlag`，才可返回 ALREADY_SIGNALED。没有把所有等待改成 0，也没有新增伪超时或信号。

原来的实现只认识有 producer 的成功返回，错误地将合法的“从未 fenced”失败返回直接升级为进程 FATAL。基准中无条件返回 0 也不能作为本端正确语义的证明。

## 后续 fence 的 CPU-flush 位

原 renderer 在 LR `0xdc05c4` 的四参数 fence 调用传入 condition=0、flags=1。`NVN_SYNC_FLAGS_FLUSH_FOR_CPU_BIT` 是合法位 1，不能继续仅接受 0 后让下一处立即 FATAL。

当前 `nvnQueueFenceSync` 仅对 condition=0、flags=0 或 1 开放；其它条件／未知位保留拒绝。该 NVN **协议队列没有 NVN GPU executor／GPU writer**，已接受的工作是 CPU 状态与不可变捕获数据；CPU-flush 路径在真实 event 发布前执行 `atomic_thread_fence(memory_order_seq_cst)`。native event 的创建／销毁、pin／busy／generation、clear/set 失败检查及 revision 规则不变。

这里的 `QUEUE_IDLE` 只描述 NVN 协议队列，**不代表 native GXM GPU 已完成**。GUI／movie 的 GXM Begin／Draw／End／Finish、单持久 emitter、纹理／图集 lease 延迟释放，仍走既有原生呈现后端，不能用此 event 提前 frame_done 或释放资源。没有将 `CommandBufferFenceSync` 的协议 no-op 改写成 GPU 完成，也不据此声称整个 NVN 同步族已适配。

## 依据与验收边界

- API 枚举：[ScarletNX NVNsyncWaitResult](https://scarletnx.github.io/manual/nvn/e/NVNsyncWaitResult.html)。
- CPU-flush 位：[公开重建的 nvn::SyncFlagBits](https://smo.monsterdruide.one/docs/structnvn_1_1SyncFlagBits.html)。
- 从未 fenced 的驱动返回行为：[Longshot issue 1515](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/1515)。这是外部研究报告，**不是本项目自行实机验证的证据**；不复制私有驱动代码。
- 本地证据位于 `build/native-title-v243/evidence/`：`v256-run-capture-v2`、`nvn-sync-before-v1`、`nvn-sync-portable-barrier-before-v1`、`nvn-sync-review-v1`。先前 capture-v1 的缺文件失败、ABI-v1 的 tuple 字段错误、ABI-v2 的 HTTP403 均保留，不追认为通过。
- 本轮由父会话自行处理，无子代理、无 guest／基准运行或功能夹具。主动 LSP 请求因该源文件超过 5000 行限制被拒绝覆盖，**不能称 LSP clean**；编译与链接另看正式回执。

以上是源码语义及实际故障记录，不是原厂牌→movie00→可操作菜单已成功的声明；该整段仍须用户实际运行确认。

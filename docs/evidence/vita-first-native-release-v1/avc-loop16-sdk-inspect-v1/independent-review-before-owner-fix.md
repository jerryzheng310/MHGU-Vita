## Result
判定：**1 个可判定 BLOCK**，其余 5 项 PASS。BLOCK：Unmap/Delete/Term 失败路径上，owner 只被 `retain_flags()` 写成全局 int 布尔（`avc_probe_main.c:1183-1207`、`:386-392`）；真实 `uid/base/owned` 位于 `case_run` 栈上的 `CaseRuntime rt`（`:3147` 附近），函数返回后丢失，未做 uid/base/owned 静态保留。`any_retained()`（`:703-708`）只用于 PREVIEW gate 的日志参数（`:3661`），不是阻断后续 case 的判定；阻断实际依赖失败路径设置的 `g_stop_all`。故"extra owner 有 uid/base/owned 静态保留而非仅 boolean"及"any_retained 阻止后续 case"未满足。

其余 PASS：cap 恒 1/空闲槽选取/`pics[0]` 绑定实槽/0 输出还槽/guard/meta 未弱化（`:296`、`:2549-2570`、`:2600-2656`、`:2685`、`:1872-1958`）；pending 只存 slot+小 metadata、64B 采样、present OK 后才还槽（`:226-247`、`:2349-2466`、`:2333-2349`），唯一 tag→rank、只取 next、身份取各 entry（`:1780-1866`、`:2049-2089`、`:2271`）；`meas_add` 每 real output 一次（`:1958`），arrival/present 分离并由 gate 校验（`:3545-3577`）；Stop8+tail 走同一队列，`queue_empty` 防假完成（`:2950-2990`）；4 槽先 Unmap 后 Free（`:3065-3100`）；ABC 分支与 baseline 文本一致（baseline `:2057-2077`、`:2329-2360`、`:2410-2515`）；log 缓冲 768B（`:583`），QUEUE summary 17/17 参数约 340B，安全。

明确未验证：tag↔像素/轮换仅 opening-sample 证据（nearest 87/87、exact 1），非 SDK 保证；4 槽每调用 numElm=1 的轮换行为非 SDK 文档保证；未构建/未上机，4×2MiB 分配可行性未知。

## Evidence
- 已读 receipt、current 主文件关键区间、baseline 对应 symbol、`avc_probe_video.c:49-50/2478+`、`avc_probe_video.h:1-80`。
- BLOCK 证据：`retain_flags` 函数体仅 7 个 `g_retained_*` 赋值；`g_retained_out2/3` 定义 `:391-392`；`any_retained` 使用点仅 `:3661`。
- 无修改、无 bash/构建/测试/git；工具调用 14 次内。

## Open questions
none
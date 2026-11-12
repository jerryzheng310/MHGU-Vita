# 内存与显存

本页只写当前有效约束。旧预算推算、短授予实测与失败链原样归档在
[memory-before-offline-policy.md](archive/memory-before-offline-policy.md)，只作历史，不是操作指南。

## 1. 预算口径

- 真机历史转储的 `ScePhyMemPartGame` budget 为 **256 MiB**、`ScePhyMemPartGameCdram` 为 **112 MiB**。
  这是转储时刻的分区 budget，**不是当前空闲量**，也不能直接当作本次可分配额度。
- 主机 ELF／模拟器的占用不能推出实机 RAM 可装；guest 可见容量必须与真实内存相符。
- `eboot.bin` 与代码体量只说明量级，不能证明预算内成立；需要真实设备测量时另行授权，不用旧数外推。

## 2. 显存当前可核

- scanout：前／后两个 CDRAM colour block，各 2 MiB 量级，是当前唯一显式 CDRAM 占用。
- 纹理、depth、ring 都在已映射 main memory：四个 ring 块（VDM／VERTEX／FRAGMENT／USSE）用
  `USER_RW_UNCACHE`，HOST 用 `USER_RW`（cached）；这是缓存可见性声明，不是 SDK 默认错误的证明。
- PB 配置为 1 MiB；GXM driver 等内部成本另计、尚未实测，不能把总内部开销当作 1 MiB 或 0；纹理常驻与流式预算没有新的已证数字。
- 不沿用旧“CDRAM 纹理 80 MiB／96 MiB”档位，也不把它当当前规范；MSAA 关闭（单点见
  `src/platform/vita/render_config.h`）。

## 3. 短授予边界

- 现 `src/aot/hle/os_mem.c`／kernel 的额度上限与短授予是**现存实现**，未做等价或安全验收。
- 返回非 NULL 只代表拿到某个块，**不代表所请求范围全部真实映射**；越界仍有带地址的 fault 风险。
- guest 可见容量与真实内存必须相符；不得把任意巨大请求的“给块／短授予”表述为成功或安全。
- 本轮不改 WIP allocator，不宣称已修；不加内存探针、不做新 cache 工程。

## 4. 后续

需要真实设备测量时，只按新的最小目标另行授权。旧 80／96 MiB、`ngx_start` 排程猜测和旧授予日志不作
规范或验收依据。当前资源只走离线转换→端上直接文件；内存是否足够以真机可复现结果为准。

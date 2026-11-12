# `src/platform/vita/` — Vita 原生接口

只放 Vita 侧的真实 SDK 调用与薄封装，不放伪菜单或整份运行时。目标见[要求](../../../docs/requirements.md)，
盘面见[实际状态](../../../docs/status.md)。

| 文件 | 作用 | 状态 |
| --- | --- | --- |
| `aot_memory.c` | guest 内存桥：每 region 一个真实 `sceKernelAllocMemBlock(USER_RW)`，alias 共享 backing，borrow pin | 编入归档 |
| `native_mutex.[ch]` | 真实 `SceLwMutex` 叶 | 编入归档（非严格 TU） |
| `native_gxm.[ch]` | `sceGxmInitialize`、私有内存块、GPU 映射、context 所有权 | 编入归档；未导出 context |
| `gxm_scene.[ch]` | v64 诊断场景：44 mesh／46 texture、actor 5 批共享 skin、逐 Draw uniform | 编入归档；实机已显示原资源场景 |
| `gxm_menu.[ch]` | 历史纹理探针（UBC3／ETC1）与文字 | 编入归档；当前不是主入口 |
| `res_screen.[ch]`＋`res_screen_image.h`／`res_screen_font.h` | 无 GXM 的 CPU 失败屏（预烘焙 RGBA＋字模） | 编入归档；真机可用 |
| `etc1_store.[ch]` | ETC1 资源 store 扫描与核对 | 编入归档 |
| `resource_check.[ch]` | 5 个 exefs blob 与 romfs 非空的启动校验 | 编入归档 |
| `platform_vita.c` | `plat_*` OS 抽象 | 编入归档（非严格 TU） |
| `render_config.h` | 分辨率与 MSAA 单点定义 | 编入归档 |
| `aot_main.c` | **链接入口**（单独严格 TU）；当前是 v64 诊断场景 | 编入 ELF |
| `ubc_probe_data.h` | 历史探针内嵌的原版 BC3（256×256） | 保留；当前入口不引用 |
| `vita_io.[ch]` | 真实文件 I/O 叶 | 只服务旧解码线 |
| `memprobe/` | 独立内存探针 VPK（`make -C` 手动） | 无根 target 调用 |
| `debug_ui.[ch]`、`native_arbiter.[ch]` | 未接线的实验源码 | 保留，不编入 |

程序入口当前默认是生产 boot 监管候选（`rt_boot_start`＋main 结束／BUSY／RELEASED／owner／NPDM
监管；**未 SDK 验证**）；`MHGU_DIAGNOSTIC_SCENE_LINK=1` 是 v64 诊断场景。下一队列是离线各类型
converter → 定位真实 ARC／TEX 入口与直接文件 HLE → 接原版 boot／CG／声音／菜单；见[计划](../../../docs/plan.md)。
原版 romfs 只作开发机离线输入，端上只直接读转换文件；PSV 不读／挂载／构造 RomFS 镜像。
图形与纹理约束见[图形路线](../../../docs/graphics.md) 与 [纹理路线](../../../docs/textures.md)。

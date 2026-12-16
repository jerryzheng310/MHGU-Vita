# 基准复用地图

基准 `references/MHGURecomp` **始终只读**（审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`）。

> **复用优先**：基准已有或可由其生成器产出的原函数，不在本项目重复手写。移植代码写在
> 本项目自己的源里，不往 `references/` 写，也不把改动回灌。

## 1. path → 角色 → Vita 接缝

| 基准路径 | 角色 | Vita 侧接缝 |
| --- | --- | --- |
| `README.md`、`docs/STATUS.md` | 口径：Switch MHGU 1.4.0、`NX-NXFP2-a32`、NintendoSDK 4.4.2、AArch32→C | 输入已匹配：`references/repacks/switch_pack/updated/`（main BuildID `fb08f1d2…`） |
| `Makefile`、`tools/gen.py` | 生成 `generated/main_NNN.c`／`sdk_NNN.c`；不提交游戏文件与生成 C | 维护副本 `tools/aot/`（MIT 保留）；`--original-instructions` 策略、`lifter.py` 双寄存器越界检查；`references/` 未改 |
| `runtime/main.c` | 启动序 `main → boot → … → nn::init::Start` | 静态可执行：`src/aot/runtime/boot.c`；入口是 `src/platform/vita/aot_main.c`（生产默认调用 `rt_boot_start`，显式 `MHGU_DIAGNOSTIC_SCENE_LINK=1` 才选诊断场景） |
| `runtime/gamelib.c`／`gamelib.h` | 动态库形态 dlopen＋ABI／id 校验 | `gamelib_static.c` 直接绑定 `mhgugame_tables`（ABI 1＋编译期 gid 校验），不 dlopen |
| `tools/gamelib_entry.c` | 编译期静态函数表 | 编进 `libmhgugame.a` 的接入点；表的外形不是判断执行方式的依据 |
| `runtime/loader.c` | NSO／MOD0 装载：dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS | `src/aot/runtime/loader.c`（三 native 视图、exact-view protect） |
| `runtime/cpu.h`、`runtime/rt.h` | AOT 执行约定：`Cpu`、`LD*`／`ST*`、guest 地址布局 | `src/aot/include/` 下的维护副本；`Cpu` 布局与断言未动 |
| 基准 runtime kernel／HLE／services | Horizon SVC、nnSDK 服务、线程与分派 | `src/aot/runtime/`＋`src/aot/hle/`；角色索引见[Switch API 适配](compatibility/README.md) |
| 图形后端（NVN） | 命令流、shader、显存 | 不翻译：只作场景提取，渲染用 GXM 自建 |
| 影片／输入／线程 | FFmpeg 影片、SDL3 输入、pthread | 影片由 `movie.c` 对接离线媒体与 Vita 解码，原版启动流程待验收；输入接 `sceCtrl`；线程走原生 |
| `runtime/platform.h` | `plat_*` OS 抽象 | `src/platform/vita/platform_vita.c` |
| `runtime/interp.c` | 可选解释回退 | 生产不链接／关闭 |

## 2. 本项目既有代码的分类

保留不等于已整合或已验收。

| 类别 | 模块 | 状态 |
| --- | --- | --- |
| 直接复用基准 | 基准 runtime、`tools/aot/` 副本及其生成的 C／静态表／入口表 | 主线来源 |
| PSV SDK 叶 | `vita_io.[ch]`、`native_mutex.[ch]`、`native_arbiter.[ch]` | `native_mutex` 被内存桥复用；`native_arbiter` 未验收、暂停；`vita_io` 只服务旧解码线 |
| 旧解码底座 | `src/runtime/`、`src/app/vita_main.c`、`src/compat/3ds/` | 根 `Makefile` 的 `vita-runtime` 仍编它，**不是本路线**；保留未删 |
| 手写游戏函数 | `src/recompiled/`（application、hooks、startup、type registry、boot、worker、svc_platform） | 采用基准之前的逐函数还原产物，未接生产，停止扩写 |

当前 v64 诊断场景由 `src/platform/vita/gxm_scene.c` 承担，实机已显示原资源场景；生产 ELF 与轻量诊断
link 分离，后者不链游戏表。

## 3. 判断执行方式的纪律

寄存器上下文、guest 地址访问、静态函数表都只是 AOT ABI 的外形，不能据此判为解释器；基准里确实存在
可选解释器 `interp.c`，须按实际链接与调用路径判断。生产要求：无 JIT、无运行时取指／解码、不链接解释回退。
未知强导入必须显式 FATAL 并关闭 borrow，不用 `hle_register(name,NULL)` 的默认 0 假成功；ELF weak
未定义按合法 0 保留。

## 4. guest 地址口径（离线读 `main` 时必须遵守）

MHGU 1.4.0 的 `main` 加载基址为 `0x200000`。生成代码里的常数可能是地址、偏移或普通立即数。先按原指令计算有效地址，再判断所属模块。对 main 内的 guest VA，可用 `tools/aot/nso.py` 解压各段后读取 `Nso.image[va - 0x200000]`。压缩文件的字节偏移不能直接代替模块内偏移。运行时仍通过 region bridge 访问 guest 地址。

| 段 | 模块内偏移区间 | 加载后 guest VA 区间 | 压缩文件起点 |
|---|---|---|---|
| text | [0, 0x13f1dec) | [0x200000, 0x15f1dec) | 0x101 |
| ro | [0x13f2000, 0x172e6fa) | [0x15f2000, 0x192e6fa) | 0xb5d18a |
| data | [0x172f000, 0x184ad78) | [0x192f000, 0x1a4ad78) | 0xd329b0 |
| MOD0 BSS | [0x184b000, 0x2146788) | [0x1a4b000, 0x2346788) | 无文件内容 |

旧稿按未加基址的范围判断 guest VA，故撤销“53,655 处都在 BSS”的推论。NSO 头部的零填充长度包含对齐空间，映像末端为 `0x2347000`。在 `f_87efc8` 中，`0x87f0b0 + 0x11bb7a0 = 0x1a3a850` 和 `0x87f09c + 0x11ba3b4 = 0x1a39450` 都位于 data。两项均有 `R_ARM_RELATIVE` 重定位，加数分别为 `0x2125298`、`0x2126a64`，加基址后指向 BSS 的 `0x2325298`、`0x2326a64`。离线可以定位这两个槽，槽内运行时对象仍须按实际生命周期读取。

同一函数的 `0x87f098 + 0xeecfd2 = 0x176c06a` 指向 ro 中的 `movie\movie06`。另见[影片资源名](native-media.md)。核对记录在 `build/native-title-v243/evidence/draw-origin-{address-review,movie-formats}-v1/`。

# src/aot — AOT runtime headers and Vita implementations

Generated game C is compiled against these headers and linked with these runtime objects into
`libmhgugame.a` by `tools/vita/gen_game.py`.

## include/

- `cpu.h` — adapted copy: no `GUEST_BASE` window (the macro is deleted, not zeroed). `LD*`／`ST*` go
  through `aot_memory.h`, are width-aware and copy per owning region, so a guest access that crosses
  adjacent but physically discontiguous native memory still works. A failed access aborts with the real
  guest address, width and native code — never a silent 0. `Cpu` layout and its `offsetof` assertions are
  unchanged from the reference.
- `vfp.h`、`neon_rt.h`、`gamelib.h` — byte-identical to `references/MHGURecomp/runtime`, MIT kept in
  `LICENSE`.
- `rt.h`、`kernel.h`、`platform.h`、`hle.h`、`ipc.h`、`os_mem.h`、`trace.h`、`boot.h` — local copies /
  declarations for the Vita side. `rt.h` carries the guest address layout and the `rt_dispatch` family.

## runtime/

| 文件 | 作用 |
| --- | --- |
| `boot.c` | 启动库：`sceAppUtilInit` → memory／budget → 静态表 → Loader → Kernel → Dispatch → fsRoots → time／input → 实际 NPDM → 原 `nn::init::Start`＋rtld callbacks |
| `loader.c` | 真实 NSO／MOD0：dynamic／hash／sym、REL／ABS32／GLOB_DAT／JUMP_SLOT／RELATIVE／TLS、main／sdk 三 native 视图、exact-view protect |
| `gamelib_static.c` | 直接绑定 `mhgugame_tables`，校验 ABI 1／六表／编译期 gid，不 dlopen |
| `kernel.c` | Horizon SVC：QueryMemory（从 backed views 派生）、heap grow／shrink、protect split、MapMemory alias、TLS、原生线程、共享内存 0x13／0x14 |
| `dispatch.c` | 静态分派表、排序、`rt_dispatch`／`rt_svc`／`rt_ticks`；未知入口 fail closed |
| `ipc.c` | CMIF transport＋`sm:`／`fsp-srv`／`time:u`／`time:a`／`time:s` |
| `fs.c` | 真实 `sceIo*` 文件系统提供者与存档 journal（含已知限制）；不含 RomFS storage，IStorage 200／202／203 仍 error |
| `time.c` | 真实 RTC64／steady／NetworkTick |
| `trace.c` | 有界诊断日志（行数上限，写 `ux0:data/mhxx/trace.log`） |
| `simd_int.c`、`neon.c` | 与参考逐字节一致的 portable C DSP／CRC／NEON AES |

## hle/

| 文件 | 作用 |
| --- | --- |
| `libc.c` | guest `mem*`／`str*`／AEABI div／ARG64，跨 native 视图读写 |
| `abort.c` | guest `abort`／`exit` → 真实 native 行为 |
| `input.c` | 30 个 `nn::hid` 名接真实 `sceCtrl`（仅 Npad0 FullKey） |
| `movie.c` | 17 个 `nn::movie` 强导入的侧表实现；不解码 |
| `nvn.c` | 75 个 NVN 入口；未实现入口计数并返回 0 |
| `set.c`、`am.c`、`misc.c`、`lm.c` | `nn::settings`／AM／杂项／LM 的命令面 |
| `os_mem.c` | 现存额度上限＋短授予实现；未做等价／安全验收（见 docs/memory.md） |

## 边界

- 生产不链接 `interp.c`，无 JIT、无运行时取指／解码。
- 资源只走离线转换→端上直接文件；PSV 不读／挂载／构造 RomFS 镜像，不恢复 fsp storage。
- 未实现的请求 fail closed，不造 Result 0、假句柄、假 TLS／exidx。
- 当前入口 `src/platform/vita/aot_main.c` 跑 v64 诊断场景（`gxm_scene_show`，原资源场景）；`boot.c`
  的启动链在归档里但未从入口调用。
- v64 已由用户在实体 PSV 确认龙／地图／天空贴图正常；这不是游戏启动或原版流程验收。生产 ELF 与
  轻量诊断 link 分离，后者不链游戏表／生成代码。

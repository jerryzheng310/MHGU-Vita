# 启动观察包 v185（boot-observe-v1）

这是**启动链观察包**，目标是让原版启动链（rt_boot_start→nn::init::Start→挂载→线程/服务→原版资源请求）第一次在实机走到原版资源打开与开场 CG；它不是可玩版宣称，标题即 `MHGU Vita Boot Observe1`（TITLE_ID `MHGU00071`，覆盖安装）。

## 交付物

- 程序 VPK：`build/vita-vpk/boot-observe-v185/MHGU-Boot-Observe.vpk`
  76,110,076 B，SHA-256 `fbdb49d3934f68b3eadd8d961227ab01b42d3189173ae1e0346af8e28c1d4882`
  （eboot 216,216,134 B，SHA `192b50c1…d712c2`；源码＝v184 提交 `93375a0` 及之后的工具/文档提交，vita 链接源码自 v184 未变；检查 [artifact-inspect-v2](artifact-inspect-v2/summary.json)）
- 资源 ZIP（v2，现行）：`build/vita-resource-zip/boot-obs-v1/MHGU-BootRes-v2.zip`
  79,141,931 stored B，SHA-256 `092d4f884b21fc6890827a8c87ead0b71358e4e41bd0d974fcc054e0471d89f9`
  16 个 STORED 成员：v1 的 14 个（9 boot 散文件恒等＋`root.arc` 92 B 索引＋SPK store＋package-info＋manifest）**＋顶层 `main`＋`sdk` 两个原 NSO**（buildID 门 `fb08f1d2…`/`cb8e7f9a…`，双读稳定＋zip 内 SHA 复核）。
  v1 ZIP（60,713,237 B，`25de0419…`）因缺 NSO 被模拟器首跑证伪（[emulator-run-v1](emulator-run-v1/summary.json)），保留不删；两包都不含 NSO 以外新增顶层项，旧解包内容无需清理，覆盖解压即可。

## 安装（两件事都要）

1. 安装 VPK（覆盖旧 `MHGU00071`）。
2. 把 ZIP 解到 **`ux0:/data/mhxx/data/`**（ZIP 顶层是 `main`、`sdk`、`nativeNX/`、`native/cpu/`、`boot-resource/`；guest 挂载根＝`ux0:/data/mhxx/data`，store 根＝`ux0:/data/mhxx/data/native/cpu`）。已有旧 `native/` 内容（如 media）可保留。

## 运行与观察

启动后看 `ux0:/data/mhxx/aot.log`（每次启动自动清旧）。期望顺序：日志 READY→启动监督/NPDM→挂载→线程与服务→首次原版资源打开（`nativeNX\sa\NX\root.arc` 92 B 索引 → SPK kind2 store 读取）→继续向开场 CG。任何 INCOMPLETE/NOTREADY/FATAL 行都是本包要采集的第一手事实；资源面按设计 fail-closed（未知类型/缺文件明确报错，不假成功），停在缺资源属于预期观察结果，不是崩溃回归。

## 诚实边界

- 资源树 `rootReady:false`：仅静态已证的 boot 最小集；菜单/场景资源未装（UI ARC 类型普查与 GXM kind3 转换已在案，未接运行时）。
- 实机 CG/菜单/音频全部 0 验收；本包验证目标是启动链观察，验收以用户实机观察为准。

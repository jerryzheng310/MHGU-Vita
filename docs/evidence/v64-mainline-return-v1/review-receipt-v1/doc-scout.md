## Result
按范围只读核对指定文档：**v64 的逐 Draw uniform 生命周期组合应冻结为唯一修复基线**；用户实机只确认龙／地图／天空贴图正常，不能扩写为骨线 inverse bind、LMT、草、原版 CG 或菜单通过。建议 **10 文件一次写者范围**，历史正文逐字搬新 archive；本次零编辑。

## Evidence
只读核验：
- `ls -d build/vita-vpk/experimental-v75/MHGU-Scene38.vpk build/vita-vpk/experimental-v72` → `No such file or directory`，plan.md:9／textures.md:220 的包不可用。
- `grep -n "Reserve\|SetUniformDataF\|SetDefault\|container14" src/platform/vita/gxm_scene.c` → 209-219、2101/2113/2118/2130：`ReserveVertexDefault→SetData16→ReserveFragmentDefault→SetData4→Draw`，注释写明 `container14, not explicit slots0..13`。

**12 个活动危险／过期条目**
1. `docs/plan.md:9` — “Scene38…`init linear rc=0`”；包路径不存在，不能作当前队列。
2. `docs/textures.md:218-224` — “§8 待办：跑 v72／diagnostic-v35”；旧探针待办仍占活动节。
3. `docs/textures.md:162-168` — “Scene38…init linear…⇒ 转 PVRTC4”；与现行仅 Swizzled 冲突。
4. `docs/textures.md:32-35` — “原场景仍不可见…不等于纹理画面验收”；未记录 PSV 已见龙／地图／天空。
5. `docs/status.md:16,18,52,81` — “待验／根因未确认／两个候选／尚待PSV”；与 v64 实机确认矛盾。
6. `docs/status.md:51` — “旧版…纹理…实机未验”；旧版失败应限定为历史。
7. `docs/graphics.md:24,66` — “原场景恢复待实机／待PSV”；同上。
8. `docs/graphics.md:31` — “纹理（含龙体）未通过”；未限定 v53 模拟器组合。
9. `docs/README.md:5-6` — “v95…纹理格式探针”；与 status v131／Scene64 不一致。
10. `README.md:13-17` — “当前入口是纹理格式探针…下一节点纹理收口”；入口／下一节点过期。
11. `AGENTS.md:22` — “Qwen3.8 Flash…xhigh”；模型硬编码过期，应服从最新用户／本机配置，不改 global。
12. `src/platform/vita/README.md:11-15,23` — “aot_main 是纹理探针／ubc_probe 被入口硬依赖”；实际 `gxm_scene_show()`，表缺 `gxm_scene`。

**10 文件一次写者范围（9 改＋1 新 archive）**
1. `docs/plan.md`：删 Scene38；冻 v64；队列改 `rt_boot_start`→CG→原版菜单→选档／建角／进村。
2. `docs/status.md`：Scene64 改用户实机确认（龙／地图／天空；55 pairs／56 Draw rc0）；留 v63 一行 guard（default=14，不是 container0）；骨线／LMT／草／CG／菜单不升级；旧 scene 行＋§4 入 archive。
3. `docs/graphics.md`：冻每 Draw `ReserveV→SetData16→ReserveF→SetData4→Draw`，不 SetDefault；bones LESS/ALWAYS 各一对、gizmo backdrop＋每轴一对；container14；旧 v57-v64 入 archive。
4. `docs/textures.md`：冻 BC1/BC3 原块→Tegra blocklinear→tight linear→GXM Swizzled，只 `TextureInitSwizzled`，不 Linear／白块回退；用户确认龙／地图／天空；§7-§8＋v39-v46 入 archive；余留 mip／alpha／雾／草。
5. `docs/README.md`：当前行改 v131＋Scene64 诊断，加 archive 链接。
6. `README.md`：当前入口／下一节点同步。
7. `AGENTS.md`：模型行改“最新用户指定＋本机配置”，不改全局。
8. `src/platform/vita/README.md`：补 `gxm_scene.[ch]`／`scene_pack_data.h`／`shaders/`；`aot_main`=`gxm_scene_show()`；`ubc_probe_data.h` 标 legacy；下一步 `rt_boot_start`。
9. `docs/decisions.md`：新增 uniform 生命周期／纹理路径／骨线方法冻结；澄清“UBC3 直通＝BC 原块＋Swizzled，非 Linear”。
10. `docs/archive/scene-texture-probe-history-v1.md`（新）：把 `status.md` 18-27、54-81，`graphics.md` 54-70，`textures.md` 125-829 **逐字**搬入，加来源行号与“历史，非当前规范”页眉；活动页只留链接。

边界：只动文档正文；`docs/evidence/`、旧 VPK、`references/`、`debug/`、用户 assets、源码 WIP 一律不动；不跑生成／测试／构建／Git 写／网络。Scene64 仅证明龙／地图／天空贴图，未证明骨线 inverse bind、LMT、草、CG、菜单。两处一行残留：`src/aot/README.md:48`、`docs/mhgu-recomp-reuse.md:14`。

## Open questions
none
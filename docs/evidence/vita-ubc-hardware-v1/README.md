# Scene55 实机故障与 Scene56 修正

## 日志来源与实际失败

用户明确：`debug/aot.log`来自PSV，`debug/aot1.log`来自模拟器。两份原始字节、hash、mtime及来源保存在`capture-v1/`。
这次实机日志是v55，已进入main、暂存pack并建立GXM／shader；旧v53模拟器capture仍保留为模拟器证据，不改写来源。

实机白色BC1 utility和首张龙BC3的`TextureInitLinear`均返回`0x805b0009`，即SDK声明的`SCE_GXM_ERROR_UNSUPPORTED`；
同块RGBA gradient linear返回0。其余45张资产尚未尝试，不能宣称全部实测失败或成功。
随后场景abort，调用`res_screen_show`。当前入口未调用ROMFS验证；pack全部内嵌，日志没有“romfs empty”。
旧`res_screen_show`忽略传入的两行文字，直接画`res_screen_image.h`中写死的“RESOURCE CHECK FAILED / ROMFS IS EMPTY”。
这是误导性旧错误屏，不是本次资源缺失，不能通过跳过资源检查来修。

另一个独立缺陷：纹理取自`pack->blob`的.rodata，而非GPU映射后的暂存block。
实机tex0旧data=8130abc0；已map base=70500000、offset=2BE000，正确暂存指针应为707BE000。
该缺陷被前面的unsupported阻断，不能说已经观察到它造成GPU读取失败。

## 实施

- `tex_blocklinear.py`保持Tegra→tight linear的原语义，分类／alpha角色仍读线性BC。
- 新`tex_gxm.py`将选出的46张level0按**4×4 BC块**重排为GXM Swizzled：row位占Morton偶位、column占奇位，矩形长轴分band；
  BC1块8B、BC3块16B原样搬运，不解码重编码。最终payload加layout bit3=8，原角色bits0..2不变。
- 公开vitaGL `source/utils/gpu_utils.c`的`d2xy_morton/dxt_compress`及DXT上传路径提供布局参考；
  URL、抓取hash及本地原文位置在`vitagl-public-source-v1/`、`vitagl-gpu-source-v1/`。
  本项目按独立数学公式实现，未复制压缩器／shader／GXP；`gxm-twiddle-profile-v1`与`native-bytes-check-v1`交叉核对该扫描。
- renderer只给资产UBC调用`InitSwizzled`，不试Linear、不自动猜布局。使用mapped staging base+offset，减法检查防止边界溢出并记录地址范围。
- 任一资产纹理失败即返回真实错误，删除白块替代。白utility改为8×8 RGBA8 Linear，仅供绘图辅助，不冒充资产。
- `gxm_scene_last_failure()`保存阶段、纹理名和真实SDK rc；未调用SDK的本地校验明确写`local ... SDK not called`，不伪造SDK返回码。
- `res_screen_show`复用已有文字屏／字库，真正渲染传入信息及日志路径，START退出。旧图片、烘焙工具、resource_check原文件保留，但不在该显示路径中。
- Scene56保留轻量诊断链接和原控制／绑定／pose，仍非完整游戏入口；未改资源根、SFO权限、heap或设备配置。

## 父会话正式结果

所有正式命令通过`evidence_run.py`新目录单次执行，无超时／自动重试／清理失败。

| 证据目录 | rc | 结果 |
| --- | ---: | --- |
| `source-lint-v1` | 0 | 新helper与packer Python lint |
| `native-pack-v1` | 0 | 新pack／header生成与完整反读；10512资产f32权重、55骨边、44mesh／46纹理 |
| `native-bytes-check-v1` | 0 | 全46张inverse等于旧线性BC字节；角色bits未变；几何prefix2875392 B、skin manifest、actor落点硬门与旧包相同 |
| `vita-archive-v1` | **91** | v122失败：移除旧图片日志后g_fb_uid只写未读；严格Werror拦下，原目录保留 |
| `vita-archive-v2` | 0 | 新v123：414对象，全compilerRc0、warning0；真实文字屏成功日志记录保留的FB UID |
| `vita-link-v1` | 0 | 只抽取三个图形对象，无game表／生成代码，entry warning0 |
| `vita-elf-create-v1`、`vita-make-fself-v1`、`vpk-v1`、`artifact-inspect-v1` | 0 | SELF、字符串闸门、ZIP CRC、内嵌eboot一致、仅TITLE/STITLE变动；旧res_msg_rgba符号已不在ELF |

VPK：`build/vita-vpk/experimental-v96/MHGU-Scene56.vpk`，12,548,734 B，TITLE_ID `MHGU00071`。
SHA-256 `7c9038d527c6eb85ab287435bb6e9512eded6f2f45095cde4b0086a893f5fd75`。
blob：18,993,152 B，SHA-256 `d1ccec9f60f6336f93c66b187260026a4784b40b87f5333df79475b2509a7454`。
详细产物／源码hash、manifest和link报告见`artifact-inspect-v1/summary.json`、`final-receipt-v1/`。

## 保留的过程偏差与验收边界

只读规格侦察任务越界大量搜索并下载完整SDK CHM/PDF到/tmp，已停止；未采用这些下载内容，没有删除／回滚其盘面。
实施子任务又未经fresh GO重复编辑了res_screen.c／gxm_scene.h／ubc_pack.py；这不合规，不因编译通过改判。
父已保存实际源码及完整会话，见`post-source-audit-v1/source-and-session.json`；后续精确修正另有fresh实际副本和GO。
旧源码、用户WIP、原始输入、旧VPK和失败记录均未清理。

**Scene56的UBC Swizzled初始化、GPU采样及画面尚待PSV确认**；host rc0和地址公式检查不是硬件验收。
草／完整环境材质效果／原版LMT仍未还原；own-vertices拟合认可仍来自此前模拟器画面，不能扩大为PSV骨架通过。

# Vita 开发环境与从源码构建 v320

从仓库根目录依次执行。本流程只需要源代码、工具链和本地只读输入，不依赖历史增量目录、旧包或已装好的模拟器。只构建程序也需要 ExeFS。只做资源包可跳过着色器、archive、link 和 VPK，但仍需 generate。运行要求见[交接页](mainline-handoff.md)。

## 1. 准备开发机

下表是 2026-12-16 本机配置，未验证其他版本的兼容性。建议使用区分大小写的 Linux 文件系统。全量提取的额外空间单列在[资产说明](game-assets.md)。在同一 shell 中设置变量，输出目录必须为新路径。

| 依赖 | 位置与用途 |
| --- | --- |
| Arch Linux x86_64，Git、POSIX sh、coreutils、curl、tar、gzip | 路径解析、摘要、获取固定头文件。模型转换和打包均在开发机运行 |
| /usr/bin/python3 3.14.7，pip | 脚本使用 hashlib.file_digest，需 Python 3.11 以上。用同一解释器安装模块和运行工具 |
| /usr/bin/clang-23 23.1.5 | 需要 ARM 后端、musttail 和 __builtin_bitreverse32。Vita GCC 10 不能直接编译这些生成单元 |
| VitaSDK 2026-03-24，arm-vita-eabi-gcc 10.3.0 | 将完整 SDK 解压到 /usr/local/vitasdk 或修改 VITASDK，保留 bin、lib、arm-vita-eabi 目录及库文件。用于 sysroot、ar、最终链接、ELF 检查和封包 |
| /usr/bin/ffmpeg 与 /usr/bin/ffprobe n9.1 | 媒体转换脚本按绝对路径调用。本机 PATH 首选的另一版 ffmpeg 与该配置不同 |
| 本地离线着色器工具 | 默认 /root/test/WineVita/toolchains/shacc_host.py，同目录含 libshacccg.elf、shacc-imports.json、shacc-traps.json 和 open-shacccg/tools/oracle/unicorn_oracle.py 及其依赖。用已有授权的离线环境，换目录时传 --compiler。工具与库不进包 |
| 只读 references | 见下节。原始输入和外部工具不随 Git 提交 |

安装对应的系统包或部署已保存的工具链后核对版本。SDK 的 version_info.txt 中 vita-headers 为 `ce1a34d9317e33d0dd4facd8b103000f350a78e0`，vita-toolchain 为 `71f3789342f610a4eb3ba50fc33292c4900c6666`。本项目不需安装 PC 版游戏运行库。

```sh
set -eu
export VITASDK=/usr/local/vitasdk
export PATH="$VITASDK/bin:$PATH"
PY=/usr/bin/python3
CC_VITA=/usr/bin/clang-23
R=build/title-01
mkdir -p build
mkdir "$R" "$R/evidence"
record_step() {
    step_name=$1
    shift
    "$PY" -B tools/mhxx/evidence_run.py --out "$R/evidence/$step_name" -- "$@"
}
"$PY" --version
"$CC_VITA" --version
cat "$VITASDK/version_info.txt"
arm-vita-eabi-gcc --version
for tool in arm-vita-eabi-ar arm-vita-eabi-nm arm-vita-eabi-readelf \
    vita-elf-create vita-make-fself vita-mksfoex vita-pack-vpk; do
    command -v "$tool"
done
/usr/bin/ffmpeg -version
/usr/bin/ffprobe -version
```

每个 record_step 会把命令、标准输出、标准错误和退出码保存在单独目录。退出码非零就停下，查看对应 stderr.bin、result.json 和阶段报告。保留原目录，按项目授权规则处理后另开目录。不要让重试覆盖旧现场。

```sh
deps="$PWD/build/vita-aot-deps/python-v1"
if [ ! -d "$deps" ]; then
    record_step python-deps "$PY" -m pip install --target "$deps" lz4==4.4.5 unicorn==2.1.4
fi
export PYTHONPATH="$deps${PYTHONPATH:+:$PYTHONPATH}"
"$PY" -B -c 'import lz4.block, unicorn, lz4; print(lz4.__version__, unicorn.__version__)'
headers=build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8
if [ ! -d "$headers" ]; then
    record_step newlib sh tools/vita/restore_newlib_target_headers.sh
fi
test -s "$headers/sys/features.h"
```

已有局部目录时先核对导入结果。若缺模块，换一个全新的 --target 并将该目录置于 PYTHONPATH 首位。本机 SDK 缺 sys/ 头，构建脚本要求有覆盖目录。恢复脚本从 VitaSDK newlib 提交 `0da3cb1dbdb85932c65b2a0f628364ce0124ea01` 下载并核验源包，离线可从同版本开发机带回含 PROVENANCE.txt 的完整目录。自定义路径要在 archive 和 link 都传 --newlib-headers。无需写入全局 SDK。

## 2. 核对只读输入

- [完整资产提取](game-assets.md)第 2 节列出 Switch 1.4.0 的路径、摘要和模块清单。
- 将只读参考仓库放到 `references/MHGURecomp`。AGENTS.md 记录审阅版本 `c25f1c88f3acb1eb0d44b15aabf95c0833b20168`，本次实际 Git HEAD 为 `555f0677e92800714f7fd0c868a0365b32780b7a`。两版 tools/gamelib_entry.c 有差异。要复现本次构建应比对下列文件，不能只按旧审阅号判断。不要原地改动参考库。
- `references/tools/hactool/lz4.c` 和 `lz4.h` 是构建依赖。打包器从 lz4.c 提取 BSD 2-Clause 许可。Python lz4 不替代 C 源文件。

```sh
git -C references/MHGURecomp rev-parse HEAD
sha256sum references/MHGURecomp/tools/gamelib_entry.c \
    references/MHGURecomp/runtime/hle/hle_symbols.txt
test -s references/tools/hactool/lz4.c
test -s references/tools/hactool/lz4.h
```

以上两个 SHA-256 依次为 `5831bd16598a2ff89ade2fde55efe10473792685772b29e31acf5d19e72ba175` 和 `224a36bcaf3509a1707bc5635642e0321c6c024d907b7688ab420118ae7cf3d8`。

## 3. 编译着色器和生成游戏 C

```sh
record_step shader "$PY" -B tools/vita/build_title_player_gxp.py \
    "$R/shaders" --header "$R/title_player_gxp.h"
header=src/platform/vita/title_player_gxp.h
if [ -e "$header" ]; then
    cmp "$R/title_player_gxp.h" "$header"
else
    record_step install-shader cp -n "$R/title_player_gxp.h" "$header"
fi
record_step generate "$PY" -B tools/vita/gen_game.py generate --out "$R/generated"
```

角色 shader 源码为 src/platform/vita/shaders/title_player_{v,f}.cg。该生成头不随 Git 提交，干净检出必须先生成。交接时头的 SHA-256 为 `60edd5fc0e5e1c4ee12e35413afca1ca5126f8e31fc3666259fab5dce5bfecf6`。若 cmp 不同，检查工具版本与着色器变更，保留原文件。其他既有嵌入头按仓库版本使用。

检查 generated/manifest.json 的两模块、original-instructions 和 gamelib_id。此输入为 `6e1647509944eb7e`。gen_game.py 调用仓库 tools/aot/gen.py，main 基址 0x00200000，sdk 基址 0x02400000。整个流程不启用解释器回退。

## 4. 交叉编译、链接和打 VPK

```sh
record_step archive "$PY" -B tools/vita/gen_game.py archive \
    --generated "$R/generated" --out "$R/archive" --cc "$CC_VITA" --jobs 4
record_step link "$PY" -B tools/vita/gen_game.py link \
    --archive-dir "$R/archive" --out "$R/production" --cc "$CC_VITA"
record_step package "$PY" -B tools/vita/pack_title_vpk.py \
    "$R/production/mhgugame-native.elf" "$R/package"
cat "$R/package/sha256.json"
```

1. archive 将 main、sdk、函数表和原生适配代码编入 libmhgugame.a。并发数 1 至 4。使用 ARMv7-A Cortex-A9、Thumb、NEON 和硬浮点 ABI。生成代码以 -O1 编译，部分高频原生文件用 -O3。
2. archive 自动对 main_165、221、302 使用 limit_video_queue.py，对 main_219 使用 pin_vertex_reads.py。在 archive/title-units 下生成受 SHA-256 保护的副本，不手改 generated。出现哈希不合应先核对输入和生成器。检查 compile-report.json、manifest.json 和 logs。
3. link 复核源文件、归档和 SDK，生成生产 ELF 与链接报告。不要传 --diagnostic-scene。不要在阶段间移动目录或混入旧对象。源码、生成器或编译选项变化后从对应输入重新构建。
4. 打包器检查 ELF 架构、符号和 SFO，调用 vita-elf-create、vita-make-fself、vita-mksfoex、vita-pack-vpk，回读校验包内的 eboot.bin、sce_sys/param.sfo、licenses/lz4.txt。标题和版本固定为 v320 / 01.77。新版本需同步调整打包器版本、文件名和交付清单。扩展内存字段保持为零。

## 5. 单独构建运行资源

```sh
record_step assets sh tools/vita/stage_title_assets.sh "$R/generated/manifest.json" "$R/assets"
sha256sum "$R/package/"*.vpk "$R/assets/"MHGU*.zip
```

这一步与[资产说明第 4 节](game-assets.md)为同一命令，只运行一次。只做资源时省略对 VPK 的 sha256sum。最终取 package 中的 VPK、assets 中的 v297 和 v319 两个 ZIP。不要安装 staging.zip。解压位置、顺序和诊断方式见[交接页](mainline-handoff.md)。Vita3K 仅作运行检查，不参与构建。构建回执不能代替实机验收。

# MHGU-Vita 根入口：唯一主线 = 以 Switch MHGU1.4 / Horizon SVC / nnSDK 系统 API 为基准，复用上游 AOT 生成 AArch32 C 并在 Vita ARMv7-A 上交叉编译（gen-game 生成 → vita-game 出 libmhgugame.a 静态 archive）；tools-test / host-test / sanitize / verify-inputs / ivfc / romfs / vita-runtime* 仅为历史测试与旧引导 targets，不是并列主线（3DS APT/SRV/CRO 不再移植，历史源码不删；不下载、不部署、不装依赖、不打包原始资源）
PYTHON   ?= python3
HOSTCC   ?= gcc
VITASDK  ?= /usr/local/vitasdk
IVFC_REPORT  := docs/evidence/ivfc-full.json
ROMFS_REPORT := docs/evidence/romfs-index.json

.PHONY: help tools-test host-test sanitize test verify-inputs ivfc romfs vita-runtime vita-runtime-hosttest vita-runtime-check gen-game vita-game

help:
	@echo 'Targets:'
	@echo '  tools-test     Python 标准库 unittest 汇总 (tools/mhxx, test_*.py, -v)'
	@echo '  host-test      运行时便携核心主机单测 (make -C tests test)'
	@echo '  sanitize       主机 sanitizer 套件 (make -C tests sanitize)'
	@echo '  test           tools-test + host-test（不含 Vita 真机）'
	@echo '  verify-inputs  fix_inputs.py --verify-only（0 写入）'
	@echo '  ivfc           verify_ivfc.py --out $(IVFC_REPORT)（只读输入）'
	@echo '  romfs          verify_romfs.py --out $(ROMFS_REPORT)（需已有匹配的 $(IVFC_REPORT)）'
	@echo '  vita-runtime      PSV 运行时引导 ARM 交叉构建 + VPK（TITLE_ID=MHXXPORT1，非游戏）'
	@echo '  vita-runtime-hosttest 运行时便携核心的主机单测（隔离 glibc 头，需干净 CPATH）'
	@echo '  vita-runtime-check    核验 vita-runtime 产物（ELF/ARM、SELF、TITLE_ID、VPK 内容）'
	@echo '  gen-game        调用本项目维护的 AOT 生成器（tools/aot/gen.py，维护自 references/MHGURecomp/tools；唯一差异是 lifter 的 LDRD/STRD Rt=r15 边界）生成 main/sdk 的 C 与 fn 表（主机构建步骤，非 PC 版游戏；输出目录必须全新）'
	@echo '  vita-game       用 Clang ARM 前端（MHGU_CC，默认 clang；VitaSDK gcc10 不认 musttail/bitreverse）+ VitaSDK sysroot/头/arm-vita-eabi-ar 把上述 C + gamelib_entry.c + 真实 native 访存桥 src/platform/vita/aot_memory.c 与既有内核叶 src/platform/vita/native_mutex.c 编成 libmhgugame.a（静态 archive，非 ELF/VPK，输出目录必须全新；guest 内存已走真实 memblock 桥，不是 GUEST_BASE 偏置，仍未接 Loader/Kernel 调用点与最终入口）'

tools-test:
	$(PYTHON) -m unittest discover -s tools/mhxx -p 'test_*.py' -v

host-test:
	$(MAKE) -C tests test

sanitize:
	$(MAKE) -C tests sanitize

test: tools-test host-test

verify-inputs:
	$(PYTHON) tools/mhxx/fix_inputs.py --verify-only

ivfc:
	$(PYTHON) tools/mhxx/verify_ivfc.py --out $(IVFC_REPORT)

romfs:
	@test -f $(IVFC_REPORT) || { echo 'missing $(IVFC_REPORT); run "make ivfc" first' >&2; exit 1; }
	$(PYTHON) tools/mhxx/verify_romfs.py --out $(ROMFS_REPORT)

# --- PSV runtime bootstrap (first V0+V1 batch) -------------------------------
# Independent targets only: they build src/runtime into
# build/psv-runtime/. No existing probe/demo recipe is invoked, so no historical
# probe product is rebuilt, touched or overwritten.
PSV_RUNTIME_OUT  ?= $(CURDIR)/build/psv-runtime/runtime-v2
PSV_HOSTTEST_OUT ?= $(CURDIR)/build/psv-runtime/hosttest-v1

# Goes through the wrapper so the output directory is guaranteed fresh and
# nothing from an earlier run can be re-packed into a new VPK.
vita-runtime:
	$(PYTHON) tools/vita/build_runtime.py --out $(PSV_RUNTIME_OUT) --vitasdk $(VITASDK)

vita-runtime-hosttest:
	$(MAKE) -C tests/runtime CC=$(HOSTCC) OUT=$(PSV_HOSTTEST_OUT)

vita-runtime-check:
	$(PYTHON) tools/vita/check_artifacts.py $(PSV_RUNTIME_OUT)

# --- Switch game code AOT (generator reuse + Vita ARM static archive) ---------
# Two independent mainline targets, both driven by tools/vita/gen_game.py, which
# refuses an existing --out instead of reusing or cleaning one, so a rerun needs a
# fresh MHGU_GEN_OUT / MHGU_GAME_OUT. The generator and the game files are only ever
# read; the archive is not the runtime's VPK and vita-runtime stays untouched.
# The AOT generator is this project's maintained copy under tools/aot (copied from
# references/MHGURecomp/tools, upstream MIT LICENSE kept alongside; gen.py/neon.py/nso.py stay
# byte-identical, lifter.py carries only the Rt=r15 doubleword guard).  gen_game.py resolves those
# four paths to tools/aot and still reads the runtime headers, gamelib_entry.c and
# hle_symbols.txt from $(MHGU_REF); gamelib_id hashes exactly that mixed, actually-used set.
# The runtime headers the generated C really compiles against are this project's copies under
# src/aot/include (cpu.h / vfp.h / neon_rt.h / gamelib.h + the new aot_memory.h); gen_game.py resolves
# those through the same resolver the id uses, so the id covers aot_memory.h too.  Guest memory has no
# GUEST_BASE bias any more: the generated code reaches it via that bridge, whose implementation
# src/platform/vita/aot_memory.c (plus the existing kernel mutex leaf src/platform/vita/native_mutex.c)
# is compiled into the SAME ARM archive with no -Wno-* suppression on the bridge.  That archive is still
# only objects: no final link/ELF/VPK, no dummyMain, and the original Loader/Kernel call sites and the
# final entry point do not call the bridge yet, so this is not "the game runs".
MHGU_REF       ?= $(CURDIR)/references/MHGURecomp
MHGU_GAME      ?= $(CURDIR)/references/repacks/switch_pack/updated
MHGU_GEN_OUT   ?= $(CURDIR)/build/mhgu-gen/game-v1
MHGU_GAME_OUT  ?= $(CURDIR)/build/vita-aot-game/game-v1
NEWLIB_HDRS    ?= $(CURDIR)/build/vita-local-deps/vita-newlib-headers-0da3cb1dbdb8
# ARM C front end for the vita-game stage only: VitaSDK gcc 10 cannot compile the generated C
# (upstream __attribute__((musttail)) return + __builtin_bitreverse32). A bare name is resolved off
# PATH by gen_game.py; an absolute path works too. The target ABI, sysroot, headers and
# arm-vita-eabi-ar still all come from $(VITASDK), so this stays a Vita cross build.
MHGU_CC        ?= clang

# Host Python AOT generation of main + sdk (both function tables included).
gen-game:
	"$(PYTHON)" tools/vita/gen_game.py generate --reference "$(MHGU_REF)" --game "$(MHGU_GAME)" --out "$(MHGU_GEN_OUT)"

# ARM objects + libmhgugame.a from that directory, compiled by the Clang ARM front end ($(MHGU_CC))
# against the VitaSDK sysroot; no link, no VPK, no device run.
vita-game:
	"$(PYTHON)" tools/vita/gen_game.py archive --reference "$(MHGU_REF)" --generated "$(MHGU_GEN_OUT)" --out "$(MHGU_GAME_OUT)" --vitasdk "$(VITASDK)" --newlib-headers "$(NEWLIB_HDRS)" --cc "$(MHGU_CC)"
